#include "StereoCamera.h"
#include "Il2Cpp.h"
#include "OpenXRBridge.h"
#include "DesktopPacing.h"
#include "UIOverlay.h"
#include "VRMath.h"
#include "UnityTexture.h"
#include "StereoCulling.h"
#include "ShadowCulling.h"
#include "FirstPerson.h"
#include "CameraPostEffects.h"
#include "GamepadShortcuts.h"
#include "MenuShortcuts.h"
#include "NativeUIPasses.h"
#include "FogCards.h"
#include "NativeCameraReturn.h"
#include "NativeEnvironment.h"
#include "DesktopRenderPolicy.h"
#include "HdrpTiming.h"
#include "NativeVrsPass.h"
#include "BufferUploads.h"
#include "GpuPassTrace.h"
#include "DlssBridge.h"
#include "IncrementalGcPressure.h"
#include <MinHook.h>
#include <algorithm>
#include <chrono>
#include <cstring>
namespace {
incrementalgc::Api gcSliceApi{};
uint64_t gcSliceNs{};
bool gcSliceEnabled{};
uint64_t beforeWaitGcNs{};
bool beforeWaitGcEnabled{};
int64_t beforeWaitGcReserveNs{};
bool gcReserveOverrideEnabled{};
bool gcShortSlicesConfigured{}, gcShortSlicesEnabled{};
bool periodicFullGcConfigured{}, periodicFullGcEnabled{};
incrementalgc::RecentCollection recentGc;
incrementalgc::PartialPauseHistory partialPauses;
bool gcMeasuredEnabled{};
thread_local bool observePartialGc{};
void (*originalCollectInner)(int){};
int (*collectALittle)(){};
void (*startIncremental)(){};
bool (*gcDisabled)(){};
incrementalgc::PressureReader gcPressure;
uint64_t lastEarlyGcGeneration{};
using GcClock = std::chrono::steady_clock;

uint64_t GcElapsedNs(GcClock::time_point start) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        GcClock::now() - start).count());
}

void ObserveCollectInner(int blocks) {
    if (!observePartialGc) {
        originalCollectInner(blocks);
        return;
    }
    const auto pressure = gcPressure.Snapshot();
    if (!pressure.partialStart || !pressure.thresholdBytes || pressure.allocationBytes < pressure.thresholdBytes) {
        originalCollectInner(blocks);
        return;
    }
    // This call is already under Unity's allocator lock. Read counters and time
    // the original call without making any GC/runtime calls or logging here.
    const auto begin = GcClock::now();
    originalCollectInner(blocks);
    const auto elapsed = GcElapsedNs(begin);
    if (gcPressure.FinishedGeneration(pressure.generation))
        partialPauses.Record(elapsed, GetTickCount64());
}

bool InstallGcObservation(HMODULE assembly) {
    // GameAssembly's collect-a-little inner path takes the block count in ECX.
    // Its first timed mark and finish calls were checked on the supported hash.
    auto target = reinterpret_cast<uint8_t*>(assembly) + 0x3E34A0;
    constexpr uint8_t entry[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(target, &region, sizeof(region)) || region.AllocationBase != assembly ||
        region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD) ||
        !(region.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
        std::memcmp(target, entry, sizeof(entry)))
        return false;
    if (MH_CreateHook(target, &ObserveCollectInner, reinterpret_cast<void**>(&originalCollectInner)) != MH_OK)
        return false;
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    originalCollectInner = nullptr;
    return false;
}

struct ObserveGcScope {
    bool previous{observePartialGc};
    explicit ObserveGcScope(bool enabled) { observePartialGc = enabled; }
    ~ObserveGcScope() { observePartialGc = previous; }
};

void StartEarlyCollection(const incrementalgc::Pressure& pressure, uint64_t budgetNs, bool measured) {
    lastEarlyGcGeneration = pressure.generation;
    const bool observe = gcShortSlicesConfigured || gcMeasuredEnabled;
    const auto begin = observe ? GcClock::now() : GcClock::time_point{};
    startIncremental();
    if (!observe) return;

    const auto elapsed = GcElapsedNs(begin);
    const auto done = pressure.partialStart ? gcPressure.FinishedGeneration(pressure.generation) : 0;
    const auto now = GetTickCount64();
    recentGc = (done && elapsed <= budgetNs) ? incrementalgc::RecentCollection{elapsed, now, done}
                                            : incrementalgc::RecentCollection{};
    if (gcMeasuredEnabled && done)
        partialPauses.Record(elapsed, now);
    if (measured && (!done || elapsed > budgetNs + 300'000))
        partialPauses = {};
}

incrementalgc::Work CollectPeriodicFullBeforeXrWait(uint64_t slotNs) {
    using incrementalgc::Work;
    const auto markNs = incrementalgc::FullMarkBudgetNs(slotNs);
    if (!markNs || gcDisabled() || !gcSliceApi.incremental())
        return Work::None;
    const auto pressure = gcPressure.Snapshot();
    if (!pressure.CanStartPeriodicFull(lastEarlyGcGeneration))
        return Work::None;

    const auto currentNs = gcSliceApi.read();
    if (!currentNs)
        return Work::None;
    incrementalgc::Scope slice(gcSliceApi, markNs);
    if (markNs < currentNs && !slice.AppliedNanoseconds())
        return Work::None;
    const auto latest = gcPressure.Snapshot();
    if (gcDisabled() || latest.generation != pressure.generation ||
        !latest.CanStartPeriodicFull(lastEarlyGcGeneration))
        return Work::None;

    StartEarlyCollection(latest, slotNs, false);
    return Work::PeriodicFull;
}

incrementalgc::Work CollectMeasuredBeforeXrWait(uint64_t budgetNs) {
    using incrementalgc::Work;
    if (budgetNs < incrementalgc::MinimumShortSliceNs || gcDisabled() || !gcSliceApi.incremental())
        return Work::None;
    const auto pressure = gcPressure.Snapshot();
    if (!pressure.CanStartMeasured(lastEarlyGcGeneration) || !partialPauses.Fits(budgetNs, GetTickCount64()))
        return Work::None;
    const auto currentNs = gcSliceApi.read();
    if (!currentNs) return Work::None;
    incrementalgc::Scope slice(gcSliceApi, budgetNs < currentNs ? budgetNs : 0);
    if (budgetNs < currentNs && !slice.AppliedNanoseconds()) return Work::None;

    const auto latest = gcPressure.Snapshot();
    if (gcDisabled() || latest.generation != pressure.generation || !latest.CanStartMeasured(lastEarlyGcGeneration))
        return Work::None;
    StartEarlyCollection(latest, budgetNs, true);
    return Work::MeasuredEarly;
}

incrementalgc::Work CollectBeforeXrWait(uint64_t budgetNs) {
    using incrementalgc::Work;
    if (gcDisabled())
        return Work::None;

    if (startIncremental) {
        const bool shortBudget = budgetNs < incrementalgc::MinimumSchedulingSliceNs;
        if ((shortBudget && (!gcShortSlicesEnabled || !recentGc.Fits(budgetNs, GetTickCount64()))) ||
            !gcSliceApi.incremental())
            return Work::None;
        const auto pressure = gcPressure.Snapshot();
        const auto work = pressure.Choose(lastEarlyGcGeneration);
        if (work == Work::None || (gcShortSlicesEnabled && pressure.untimedFinish) ||
            (shortBudget && (work != Work::StartEarly || !pressure.partialStart ||
                recentGc.generation != pressure.generation)))
            return Work::None;
        const auto currentNs = gcSliceApi.read();
        if (!currentNs)
            return Work::None;
        incrementalgc::Scope slice(gcSliceApi, budgetNs < currentNs ? budgetNs : 0);
        if (budgetNs < currentNs && !slice.AppliedNanoseconds())
            return Work::None;
        if (work == Work::StartEarly || gcShortSlicesEnabled) {
            const auto latest = gcPressure.Snapshot();
            if (gcDisabled() || latest.generation != pressure.generation ||
                latest.Choose(lastEarlyGcGeneration) != work ||
                (gcShortSlicesEnabled && latest.untimedFinish) || (shortBudget && !latest.partialStart))
                return Work::None;
        }
        if (work == Work::StartEarly)
            StartEarlyCollection(pressure, budgetNs, false);
        else
            collectALittle();
        return work;
    }

    incrementalgc::Scope slice(gcSliceApi, budgetNs);
    if (!slice.AppliedNanoseconds())
        return Work::None;
    collectALittle();
    return Work::Step;
}

void ConfigureGc(const std::filesystem::path& ini) {
    const auto renderUs = GetPrivateProfileIntW(L"Performance", L"IncrementalGcTimeSliceUs", 0, ini.c_str());
    const auto beforeWaitUs = GetPrivateProfileIntW(L"Performance", L"BeforeWaitGcTimeSliceUs", 0, ini.c_str());
    if (!renderUs && !beforeWaitUs)
        return;
    const auto gameAssembly = GetModuleHandleW(L"GameAssembly.dll");
    const auto bind = [gameAssembly](const char* name, uintptr_t rva) {
        const auto address = GetProcAddress(gameAssembly, name);
        return reinterpret_cast<uintptr_t>(address) == reinterpret_cast<uintptr_t>(gameAssembly) + rva
            ? address : nullptr;
    };
    gcSliceApi = {
        reinterpret_cast<decltype(gcSliceApi.incremental)>(bind("il2cpp_gc_is_incremental", 0x331A70)),
        reinterpret_cast<decltype(gcSliceApi.read)>(bind("il2cpp_gc_get_max_time_slice_ns", 0x331A40)),
        reinterpret_cast<decltype(gcSliceApi.write)>(bind("il2cpp_gc_set_max_time_slice_ns", 0x331A80))
    };
    if (!gcSliceApi) {
        Log("Incremental GC time slice bindings unavailable");
        return;
    }
    if (beforeWaitUs) {
        collectALittle = reinterpret_cast<decltype(collectALittle)>(bind("il2cpp_gc_collect_a_little", 0x3319C0));
        gcDisabled = reinterpret_cast<decltype(gcDisabled)>(bind("il2cpp_gc_is_disabled", 0x331A60));
        if (!collectALittle || !gcDisabled || !gcSliceApi.incremental()) {
            Log("Pre-wait incremental GC unavailable");
            return;
        }
        if (GetPrivateProfileIntW(L"Performance", L"StartIncrementalGcEarly", 0, ini.c_str())) {
            startIncremental = reinterpret_cast<decltype(startIncremental)>(
                bind("il2cpp_gc_start_incremental_collection", 0x331AA0));
            if (!startIncremental || !gcPressure.Bind(gameAssembly)) {
                startIncremental = nullptr;
                Log("Pre-wait GC scheduling unavailable after exact-build checks");
                return;
            }
            beforeWaitGcReserveNs=1000ll*GetPrivateProfileIntW(L"Performance", L"BeforeWaitGcReserveUs", 0, ini.c_str());
            if (beforeWaitGcReserveNs)
                beforeWaitGcReserveNs=std::max<int64_t>(2'000'000,beforeWaitGcReserveNs);
            gcReserveOverrideEnabled=beforeWaitGcReserveNs!=0;
            gcShortSlicesConfigured = GetPrivateProfileIntW(L"Performance", L"BeforeWaitGcShortSlices", 0, ini.c_str()) != 0;
            gcShortSlicesEnabled = gcShortSlicesConfigured;
            periodicFullGcConfigured = GetPrivateProfileIntW(L"Performance", L"BeforeWaitGcPeriodicFull", 0, ini.c_str()) != 0;
            periodicFullGcEnabled = periodicFullGcConfigured;
            if (periodicFullGcConfigured)
                Log("Periodic full GC scheduling enabled (Ctrl+Alt+F12 compares)");
            if (GetPrivateProfileIntW(L"Performance", L"BeforeWaitGcMeasuredCost", 0, ini.c_str())) {
                gcMeasuredEnabled = InstallGcObservation(gameAssembly);
                Log("Measured GC scheduling enabled=%d (Alt+F12 compares)", gcMeasuredEnabled);
            }
        }
        beforeWaitGcNs = uint64_t{beforeWaitUs} * 1000;
        beforeWaitGcEnabled = true;
        Log("Pre-wait incremental GC target=%llu ns earlyStart=%d reserveOverride=%lld ns shortSlices=%d (F12 compares)",
            beforeWaitGcNs, startIncremental != nullptr, beforeWaitGcReserveNs, gcShortSlicesEnabled);
        return;
    }

    gcSliceNs = uint64_t{renderUs} * 1000;
    gcSliceEnabled = true;
    Log("HDRP incremental GC time slice requested=%llu ns (F12 compares)", gcSliceNs);
}

struct Eye {void* camera{};void* transform{};void* hd{};void* texture{};ID3D11Texture2D* native{};};
Eye eyes[2];void* eyeList{};void* hdType{};std::vector<uint32_t> roots;
void* shadowCamera{};void* shadowTransform{};bool sharedShadows=true,shadowAvailable{};
bool shareWorldCull{}, worldCullConfigured{};
void (*originalRender)(void*,void*,void*,void*);void (*originalEnd)(void*,void*,void*);void (*issueEvent)(void*,int);
void (*resetCulling)(void*);void (*resetView)(void*);
void (*originalEndRequest)(void*,void*,void*,void*);size_t requestCameraOffset{};void* hdCameraField{};
void* getMain{};void* getFrame{};size_t cachedPointerOffset{};uint32_t eyeMask{};
bool enabled=true,centered{},menu{},force{},captureFirst{},objectsReady{};Vec3 origin{};Quat originYaw{};float worldScale=1;
uint64_t serial{},lastUnityFrame=UINT64_MAX,lastReport{};bool keys[256]{};
bool skipDesktopWorld=true;environment::Warmup environmentWarmup;
bool levelWarmupConfigured{}, levelWarmupEnabled{};
bool colorOnlyEyeTargets{};
void* Root(void* object){if(object)roots.push_back(il::gchandle_new(object,false));return object;}
void SetValue(void* obj,const char* method,const char* type,void* value){void* args[]={value};il::Call(obj,method,{type},args);}
void SetRef(void* obj,const char* method,const char* type,void* value){void* args[]={value};il::Call(obj,method,{type},args);}
void* ListMethod(void* list,const char* name,uint32_t count){
    // These List<T> operations have exactly one public non-explicit overload.
    thread_local std::unordered_map<std::string,void*> cache;auto cls=((il::Object*)list)->klass;auto key=std::to_string((uintptr_t)cls)+name+std::to_string(count);if(auto found=cache.find(key);found!=cache.end())return found->second;
    void* found{};void* it{};while(auto m=il::class_get_methods(cls,&it))if(!strcmp(il::method_get_name(m),name)&&il::method_get_param_count(m)==count){if(found){Log("Ambiguous List operation %s",name);return nullptr;}found=m;}cache[key]=found;return found;
}
void* ListCall(void* list,const char* name,uint32_t count=0,void** args=nullptr){return il::Invoke(ListMethod(list,name,count),list,args);}
void* AddComponent(void* go,void* cls){void* type=il::type_get_object(il::class_get_type(cls));void* args[]={type};return il::Call(go,"AddComponent",{"System.Type"},args);}
void* GetHD(void* camera){void* args[]={hdType};return il::Call(camera,"GetComponent",{"System.Type"},args);}
bool Alive(void* object){if(!object)return false;static auto method=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});void* args[]={object};return il::Value<bool>(il::Invoke(method,nullptr,args));}
bool Pressed(int key){DWORD pid{};GetWindowThreadProcessId(GetForegroundWindow(),&pid);bool down=pid==GetCurrentProcessId()&&(GetAsyncKeyState(key)&0x8000);bool pressed=down&&!keys[key];keys[key]=down;return pressed;}
void __stdcall PairRendered(int pair){
    nativevrs::RestoreAfterPair();
    if (!dlss::PairSucceeded(static_cast<uint32_t>(pair)))
        return;
    gpupasstrace::MarkRendered((uint32_t)pair);
    xr::MarkRendered((uint32_t)pair);
}
void EndCamera(void* ctx,void* camera,void* info){if(camera==eyes[0].camera)eyeMask|=1;if(camera==eyes[1].camera)eyeMask|=2;originalEnd(ctx,camera,info);}
void EndRequest(void* pipeline,void* request,void* commands,void* info){
    void* hd=*(void**)((char*)request+requestCameraOffset);void* camera{};if(hd)il::field_get_value(hd,hdCameraField,&camera);
    originalEndRequest(pipeline,request,commands,info);postfx::Observe(hd,camera);if(camera==eyes[0].camera)eyeMask|=1;if(camera==eyes[1].camera)eyeMask|=2;
}
bool CreateEyeTargets(void* rtClass, void* ctor, void* getDepth, void* destroy,
                      int width, int height, int depth) {
    struct Target {
        void* texture{};
        uint32_t handle{};
        ID3D11Texture2D* native{};
        D3D11_TEXTURE2D_DESC desc{};
    };
    Target targets[2]{};
    int format=0, readWrite=2, hide=61;
    const auto create = [&](Target& target, const char* name) {
        target.texture=il::object_new(rtClass);
        if (!target.texture)
            return false;
        target.handle=il::gchandle_new(target.texture,false);
        int targetDepth=depth;
        void* args[]={&width,&height,&targetDepth,&format,&readWrite};
        il::Invoke(ctor,target.texture,args);
        SetValue(target.texture,"set_hideFlags","UnityEngine.HideFlags",&hide);
        SetRef(target.texture,"set_name","System.String",il::string_new(name));
        if (!il::Value<bool>(il::Call(target.texture,"Create")))
            return false;
        const auto actualDepth=getDepth ? il::Invoke(getDepth,target.texture) : nullptr;
        if (depth==0 && (!actualDepth || il::Value<int>(actualDepth)!=0))
            return false;
        target.native=NativeTexture(target.texture);
        if (!target.native)
            return false;
        target.native->GetDesc(&target.desc);
        Log("Eye target %s size=%ux%u format=%d depthBits=%d",name,target.desc.Width,
            target.desc.Height,target.desc.Format,actualDepth ? il::Value<int>(actualDepth) : depth);
        return !il::failed && target.desc.Width==static_cast<UINT>(width) &&
            target.desc.Height==static_cast<UINT>(height) &&
            target.desc.SampleDesc.Count==1;
    };
    if (create(targets[0],"SyberiaVR_LeftEye") && create(targets[1],"SyberiaVR_RightEye") &&
        !memcmp(&targets[0].desc,&targets[1].desc,sizeof(D3D11_TEXTURE2D_DESC))) {
        for (int eye=0;eye<2;++eye) {
            eyes[eye].texture=targets[eye].texture;
            eyes[eye].native=targets[eye].native;
            roots.push_back(targets[eye].handle);
        }
        return true;
    }
    for (auto& target:targets) {
        if (target.texture && destroy) {
            void* args[]={target.texture};
            il::Invoke(destroy,nullptr,args);
        }
        if (target.handle)
            il::gchandle_free(target.handle);
    }
    return false;
}

bool CreateEyes(void* list){
    if(objectsReady)return true;
    auto goClass=il::Class("UnityEngine","GameObject"),camClass=il::Class("UnityEngine","Camera"),hdClass=il::Class("UnityEngine.Rendering.HighDefinition","HDAdditionalCameraData"),rtClass=il::Class("UnityEngine","RenderTexture");
    auto ctor=il::Exact(rtClass,".ctor",{"System.Int32","System.Int32","System.Int32","UnityEngine.RenderTextureFormat","UnityEngine.RenderTextureReadWrite"});
    if(!goClass||!camClass||!hdClass||!rtClass||!ctor||!NativeTextureAPI()){Log("Eye creation APIs missing ctor=%p textureAPI=%d",ctor,NativeTextureAPI());return false;}
    hdType=il::type_get_object(il::class_get_type(hdClass));
    const int w=xr::Width()?xr::Width():1280,h=xr::Height()?xr::Height():1280;
    auto destroy=il::Exact("UnityEngine","Object","Destroy",{"UnityEngine.Object"});
    // HDRP's final target copies scene depth when RenderTexture.depth is nonzero.
    // The projection layer consumes only color. HDRP still owns the scene depth.
    if (colorOnlyEyeTargets) {
        auto getDepth=il::Exact(rtClass,"get_depth");
        const auto assembly=reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
        if (!destroy || !getDepth || il::Type(il::method_get_return_type(getDepth))!="System.Int32" ||
            reinterpret_cast<uintptr_t>(il::Pointer(getDepth)) != assembly + 0x1E02D50) {
            colorOnlyEyeTargets=false;
            Log("Color-only eye targets unavailable after binding checks");
        } else if (!CreateEyeTargets(rtClass,ctor,getDepth,destroy,w,h,0)) {
            colorOnlyEyeTargets=false;
            il::failed=false;
            Log("Color-only eye target creation failed; retrying both targets with depth");
        }
    }
    if (!colorOnlyEyeTargets && !CreateEyeTargets(rtClass,ctor,nullptr,destroy,w,h,24))
        return false;
    Log("VR eye output depth copy omitted=%d",colorOnlyEyeTargets);

    int hide=61;bool no=false;
    for(int i=0;i<2;++i){
        auto go=Root(il::object_new(goClass));auto name=il::string_new(i?"SyberiaVR_RightEye":"SyberiaVR_LeftEye");void* names[]={name};il::Invoke(il::Exact(goClass,".ctor",{"System.String"}),go,names);
        SetValue(go,"set_hideFlags","UnityEngine.HideFlags",&hide);void* keep[]={go};il::Invoke(il::Exact("UnityEngine","Object","DontDestroyOnLoad",{"UnityEngine.Object"}),nullptr,keep);
        eyes[i].camera=Root(AddComponent(go,camClass));eyes[i].hd=Root(AddComponent(go,hdClass));eyes[i].transform=il::Call(eyes[i].camera,"get_transform");
        SetValue(eyes[i].camera,"set_enabled","System.Boolean",&no);
    }
    eyeList=Root(il::object_new(((il::Object*)list)->klass));ListCall(eyeList,".ctor");objectsReady=!il::failed&&eyeList;
    if(objectsReady&&shadowAvailable){auto go=Root(il::object_new(goClass));void* names[]={il::string_new("SyberiaVR_SharedShadowCamera")};il::Invoke(il::Exact(goClass,".ctor",{"System.String"}),go,names);SetValue(go,"set_hideFlags","UnityEngine.HideFlags",&hide);void* keep[]={go};il::Invoke(il::Exact("UnityEngine","Object","DontDestroyOnLoad",{"UnityEngine.Object"}),nullptr,keep);shadowCamera=Root(AddComponent(go,camClass));shadowTransform=il::Call(shadowCamera,"get_transform");SetValue(shadowCamera,"set_enabled","System.Boolean",&no);}
    if(objectsReady)postfx::SetEyes(eyes[0].camera,eyes[1].camera);
    if(objectsReady)nativeui::SetEyes(eyes[0].camera,eyes[1].camera);
    return objectsReady;
}
bool guardDesktopLimits=true;
void MaintainDesktopPacing(bool active){
    struct Backend {
        void* getSync=il::Exact("UnityEngine","QualitySettings","get_vSyncCount");
        void* getRate=il::Exact("UnityEngine","Application","get_targetFrameRate");
        void* setSync=il::Exact("UnityEngine","QualitySettings","set_vSyncCount",{"System.Int32"});
        void* setRate=il::Exact("UnityEngine","Application","set_targetFrameRate",{"System.Int32"});
        bool Read(desktopclock::Limits& out){
            if(!getSync||!getRate||!setSync||!setRate)return false;
            bool ok{};auto sync=il::Invoke(getSync,nullptr,nullptr,&ok);if(!ok||!sync)return false;out.vSync=il::Value<int>(sync);
            auto rate=il::Invoke(getRate,nullptr,nullptr,&ok);if(!ok||!rate)return false;out.frameRate=il::Value<int>(rate);return true;
        }
        bool VSync(int value){bool ok{};void* args[]={&value};il::Invoke(setSync,nullptr,args,&ok);return ok;}
        bool FrameRate(int value){bool ok{};void* args[]={&value};il::Invoke(setRate,nullptr,args,&ok);return ok;}
    };
    static Backend backend;static desktopclock::Guard guard;
    auto result=guard.Tick(GetTickCount64(),active&&guardDesktopLimits,backend);
    if(result.vSyncChanged||result.rateChanged)Log("VR desktop pacing guard removed reapplied limits vsync=%d frameRate=%d",result.vSyncChanged,result.rateChanged);
    static bool reportedFailure{};if(result.failed&&!reportedFailure){reportedFailure=true;Log("VR desktop pacing guard could not read/write native limits; retaining existing frame loop");}
}
void Render(void* pipeline,void* context,void* cameras,void* info){
    frametrace::Times times{};times.renderEntry=xr::TraceTimestamp();
    auto unityFrame=(uint64_t)(uint32_t)il::Value<int>(il::Invoke(getFrame));auto clicks=gamepadkeys::Poll(unityFrame);
    bool recenter=Pressed(VK_F2)||clicks.recenter,toggle=Pressed(VK_F5)||clicks.toggleCamera;
    if(Pressed(VK_F1)){enabled=!enabled;dlss::Invalidate();Log("Stereo enabled=%d",enabled);}
    if (Pressed(VK_F3)) {
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) {
            dlss::Toggle();
        } else if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
            dlss::CyclePreset();
        } else {
            menu = !menu;
            dlss::Invalidate();
            xr::Recenter();
            Log("Full desktop menu=%d", menu);
        }
    }
    if(Pressed(VK_F4))xr::RequestCapture();
    if(toggle)firstperson::Toggle(clicks.toggleCamera?"R3":"F5");
    if(recenter||toggle){centered=false;dlss::Invalidate();xr::Recenter();if(recenter)Log("Yaw/position recenter requested");}
    firstperson::Update(enabled&&!menu);
    if (Pressed(VK_F6)) {
        if (worldCullConfigured && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
            shareWorldCull = !shareWorldCull;
            Log("Ctrl+F6 same-frame world cull reuse=%d, qpc=%lld", shareWorldCull, times.renderEntry);
        } else {
            sharedShadows = !sharedShadows;
            Log("F6 shared shadow camera requested=%d available=%d", sharedShadows, shadowAvailable);
            xr::RequestCapture();
        }
    }
    if(Pressed(VK_F7)){
        if(GetAsyncKeyState(VK_CONTROL)&0x8000)bufferuploads::Toggle();
        else{ui::ToggleViewportCorrection();xr::RequestCapture();}
    }
    if(Pressed(VK_F8)){
        if(GetAsyncKeyState(VK_CONTROL)&0x8000)nativevrs::Toggle();
        else{postfx::ToggleDepthOfField();xr::RequestCapture();}
    }
    if(Pressed(VK_F9)){
        if(GetAsyncKeyState(VK_CONTROL)&0x8000)postfx::ToggleDeferredLighting();
        else{nativeui::Toggle();xr::RequestCapture();}
    }
    if(Pressed(VK_F10)){
        if(GetAsyncKeyState(VK_CONTROL)&0x8000)menushortcuts::Toggle();
        else{nativeui::ToggleGameplayMarkers();xr::RequestCapture();}
    }
    menushortcuts::Update();
    if (Pressed(VK_F11)) {
        if (levelWarmupConfigured && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
            levelWarmupEnabled = !levelWarmupEnabled;
            Log("Ctrl+F11 first-person warmup by level=%d, qpc=%lld", levelWarmupEnabled, times.renderEntry);
        } else {
            fogcards::Toggle();
        }
    }
    if (Pressed(VK_F12)) {
        if (GetAsyncKeyState(VK_MENU) & 0x8000) {
            if (periodicFullGcConfigured && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
                periodicFullGcEnabled = !periodicFullGcEnabled;
                Log("Ctrl+Alt+F12 periodic full GC scheduling=%d, qpc=%lld", periodicFullGcEnabled, times.renderEntry);
            } else if (originalCollectInner) {
                gcMeasuredEnabled = !gcMeasuredEnabled;
                partialPauses = {};
                Log("Alt+F12 measured GC scheduling=%d, qpc=%lld", gcMeasuredEnabled, times.renderEntry);
            }
        } else if (GetAsyncKeyState(VK_CONTROL) & 0x8000) {
            skipDesktopWorld = !skipDesktopWorld;
            Log("Performance desktop-world omission=%d (Ctrl+F12)", skipDesktopWorld);
        } else if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
            if (gcShortSlicesConfigured) {
                gcShortSlicesEnabled = !gcShortSlicesEnabled;
                Log("Shift+F12 shorter pre-wait GC slices=%d, qpc=%lld", gcShortSlicesEnabled, times.renderEntry);
            } else if (beforeWaitGcReserveNs) {
                gcReserveOverrideEnabled = !gcReserveOverrideEnabled;
                Log("Shift+F12 GC reserve override=%lld ns, qpc=%lld",
                    gcReserveOverrideEnabled ? beforeWaitGcReserveNs : 0, times.renderEntry);
            }
        } else {
            if (beforeWaitGcNs) {
                beforeWaitGcEnabled = !beforeWaitGcEnabled;
                Log("F12 pre-wait incremental GC target=%llu ns", beforeWaitGcEnabled ? beforeWaitGcNs : 0);
            } else if (gcSliceNs) {
                gcSliceEnabled = !gcSliceEnabled;
                Log("F12 HDRP incremental GC time slice requested=%llu ns", gcSliceEnabled ? gcSliceNs : 0);
            }
        }
    }
    if(!xr::GraphicsReady()){originalRender(pipeline,context,cameras,info);return;}
    if(unityFrame==lastUnityFrame){shadowcull::InvalidateWorldReuse();originalRender(pipeline,context,cameras,info);return;}lastUnityFrame=unityFrame;
    static bool first=true;if(first){first=false;int vsync=0,rate=-1;void* a[]={&vsync};il::Invoke(il::Exact("UnityEngine","QualitySettings","set_vSyncCount",{"System.Int32"}),nullptr,a);void* b[]={&rate};il::Invoke(il::Exact("UnityEngine","Application","set_targetFrameRate",{"System.Int32"}),nullptr,b);auto background=(void(*)(bool))il::resolve_icall("UnityEngine.Application::set_runInBackground");if(background)background(true);Log("HDRP Render reached; desktop vsync disabled, native background updates=%d",background!=nullptr);}
    times.controlsDone=xr::TraceTimestamp();xr::SetMenu(menu);xr::Frame frame{};frame.id=++serial;frame.unityFrame=unityFrame;
    xr::BeforeWaitGc collection{};
    if (beforeWaitGcEnabled && enabled && !menu)
        collection = {beforeWaitGcNs, &CollectBeforeXrWait, startIncremental != nullptr,
                      gcReserveOverrideEnabled ? beforeWaitGcReserveNs : 0,
                      gcMeasuredEnabled ? &CollectMeasuredBeforeXrWait : nullptr,
                      periodicFullGcEnabled ? &CollectPeriodicFullBeforeXrWait : nullptr};
    bool xrFrame=xr::Begin(frame,collection);MaintainDesktopPacing(enabled&&xrFrame);
    if(!enabled||menu||(!frame.render&&!force)){originalRender(pipeline,context,cameras,info);return;}
    if(!frame.render){
        if(!xrFrame&&!xr::BeginDiagnostic(frame)){originalRender(pipeline,context,cameras,info);return;}
        for(int i=0;i<2;++i){frame.views[i].pose.orientation.w=1;frame.views[i].pose.position={i?.032f:-.032f,0,0};frame.views[i].fov={-.75f,.75f,.75f,-.75f};}
    }
    il::failed=false;int count=il::Value<int>(ListCall(cameras,"get_Count"));void* camera=il::Invoke(getMain);bool found=false;
    for(int i=0;i<count;++i){void* args[]={&i};if(ListCall(cameras,"get_Item",1,args)==camera)found=true;}
    if(!found){camera=nullptr;for(int i=0;i<count;++i){void* args[]={&i};auto candidate=ListCall(cameras,"get_Item",1,args);if(candidate&&!il::Call(candidate,"get_targetTexture"))camera=candidate;}}
    if(!Alive(camera)){originalRender(pipeline,context,cameras,info);return;}
    if(!CreateEyes(cameras)){enabled=false;Log("Stereo disabled after eye creation failure");originalRender(pipeline,context,cameras,info);return;}
    if (xrFrame && frame.render)
        dlss::QueueInitialize(eyes[0].native, issueEvent);
    auto transform=il::Call(camera,"get_transform"),sourceHD=GetHD(camera);auto basePos=il::Value<Vec3>(il::Call(transform,"get_position"));auto baseRot=il::Value<Quat>(il::Call(transform,"get_rotation"));
    Vec3 positions[2];Quat rotations[2];for(int i=0;i<2;++i){auto p=frame.views[i].pose.position;auto q=frame.views[i].pose.orientation;positions[i]={p.x,p.y,-p.z};rotations[i]={-q.x,-q.y,q.z,q.w};}
    if(!centered){origin=(positions[0]+positions[1])*.5f;originYaw=Yaw(rotations[0]);centered=true;Log("Recenter origin=(%.3f %.3f %.3f)",origin.x,origin.y,origin.z);}
    auto heading=Mul(baseRot,Inv(originYaw));float nearZ=std::max(.03f,il::Value<float>(il::Call(camera,"get_nearClipPlane"))),farZ=il::Value<float>(il::Call(camera,"get_farClipPlane"));farZ=std::max(nearZ+1,farZ);
    const auto levelGeneration = nativecamera::LevelGeneration();
    const auto cameraGeneration = nativecamera::Generation();
    dlss::ObserveCamera(camera, cameraGeneration, levelGeneration);
    const auto environmentKey = environment::KeyForFrame(reinterpret_cast<uintptr_t>(camera),
        levelGeneration, cameraGeneration, levelWarmupEnabled);
    if (environmentWarmup.Observe(environmentKey) && levelWarmupConfigured)
        Log("Native environment warmup level=%llu cameraSelection=%llu frames=%u", environmentKey.levelGeneration,
            environmentKey.cameraGeneration, environmentWarmup.Remaining());
    bool uiReady=ui::Begin(context,camera,frame.id);
    const bool trackedGameplay = nativeui::GameplayMarkersInEyes();
    desktoprender::State desktopState{skipDesktopWorld,xrFrame&&frame.render,found,!il::Call(camera,"get_targetTexture"),uiReady,trackedGameplay,xr::MirrorAvailable(),environmentWarmup.NeedsNative()};
    bool mirrorDesktop=desktopState.CanOmitWorld();int renderedDesktop=count;
    ListCall(eyeList,"Clear");for(int i=0;i<count;++i){void* args[]={&i};void* item=ListCall(cameras,"get_Item",1,args);if(mirrorDesktop&&item==camera){--renderedDesktop;continue;}void* add[]={item};ListCall(eyeList,"Add",1,add);}
    Vec3 gamePositions[2];Quat gameRotations[2];float fovs[2][4]{};
    bool no=false;int noAA=0;for(int i=0;i<2;++i){
        auto& eye=eyes[i];SetRef(eye.camera,"CopyFrom","UnityEngine.Camera",camera);resetCulling(eye.camera);SetRef(eye.camera,"set_targetTexture","UnityEngine.RenderTexture",eye.texture);SetValue(eye.camera,"set_enabled","System.Boolean",&no);
        SetValue(eye.camera,"set_nearClipPlane","System.Single",&nearZ);SetValue(eye.camera,"set_farClipPlane","System.Single",&farZ);
        if(sourceHD){void* args[]={eye.hd};il::Call(sourceHD,"CopyTo",{"UnityEngine.Rendering.HighDefinition.HDAdditionalCameraData"},args);}
        il::Field(eye.hd,"xrRendering",&no);il::Field(eye.hd,"allowDynamicResolution",&no);il::Field(eye.hd,"allowDeepLearningSuperSampling",&no);il::Field(eye.hd,"antialiasing",&noAA);il::ReferenceField(eye.hd,"volumeAnchorOverride",transform);
        auto pos=basePos+Rotate(heading,positions[i]-origin)*worldScale;auto rot=Mul(heading,rotations[i]);SetValue(eye.transform,"set_position","UnityEngine.Vector3",&pos);SetValue(eye.transform,"set_rotation","UnityEngine.Quaternion",&rot);resetView(eye.camera);
        gamePositions[i]=pos;gameRotations[i]=rot;auto runtimeFov=frame.views[i].fov;fovs[i][0]=runtimeFov.angleLeft;fovs[i][1]=runtimeFov.angleRight;fovs[i][2]=runtimeFov.angleUp;fovs[i][3]=runtimeFov.angleDown;
        auto f=frame.views[i].fov;auto projection=Projection(f.angleLeft,f.angleRight,f.angleUp,f.angleDown,nearZ,farZ);SetValue(eye.camera,"set_projectionMatrix","UnityEngine.Matrix4x4",&projection);void* add[]={eye.camera};ListCall(eyeList,"Add",1,add);
    }
    if(il::failed){ui::End();enabled=false;Log("Stereo disabled after camera setup invocation failure");originalRender(pipeline,context,cameras,info);return;}
    bool prepared=false;
    if(shadowAvailable&&sharedShadows&&shadowCamera){auto common=stereocull::Build(gamePositions,gameRotations,fovs,nearZ,farZ);if(common.valid){
        SetRef(shadowCamera,"CopyFrom","UnityEngine.Camera",camera);resetCulling(shadowCamera);SetRef(shadowCamera,"set_targetTexture","UnityEngine.RenderTexture",eyes[0].texture);SetValue(shadowCamera,"set_enabled","System.Boolean",&no);SetValue(shadowCamera,"set_nearClipPlane","System.Single",&common.nearClip);SetValue(shadowCamera,"set_farClipPlane","System.Single",&common.farClip);SetValue(shadowTransform,"set_position","UnityEngine.Vector3",&common.position);SetValue(shadowTransform,"set_rotation","UnityEngine.Quaternion",&common.rotation);resetView(shadowCamera);SetValue(shadowCamera,"set_projectionMatrix","UnityEngine.Matrix4x4",&common.projection);prepared=!il::failed;
        if(il::failed){sharedShadows=false;il::failed=false;Log("Shared shadow camera setup failed; baseline shadows retained");}
    }}
    shadowcull::Prepare(shadowCamera,eyes[0].camera,eyes[1].camera,prepared,shareWorldCull && mirrorDesktop);
    static bool firstRender=true;if(firstRender)Log("First eye camera list entering native HDRP Render");
    eyeMask=0;
    fogcards::Prepare();times.setupDone=xr::TraceTimestamp();
    gpupasstrace::PairScope gpuTiming(frame.id, xrFrame && frame.render, eyes[0].camera, eyes[1].camera, renderedDesktop);
    {
        struct UIScope {~UIScope(){ui::End();}} uiScope;
        struct FogScope {~FogScope(){fogcards::End();}} fogScope;
        struct BodyScope {bool active{firstperson::BeginBodyRender()};~BodyScope(){if(active)firstperson::EndBodyRender();}} body;
        times.bodyDone=xr::TraceTimestamp();
        // Give the rest of the Unity frame its original collection budget.
        incrementalgc::Scope gcSlice(gcSliceApi, gcSliceEnabled && xrFrame && frame.render ? gcSliceNs : 0);
        times.hdrpGcTimeSliceNs = gcSlice.AppliedNanoseconds();
        hdrptiming::FrameScope hdrpTiming(times.hdrp, times.bodyDone != 0);
        times.nativeBegin=times.hdrp.bindingMask || times.hdrpGcTimeSliceNs ? xr::TraceTimestamp() : times.bodyDone;
        ObserveGcScope observeGc(collection.measuredStep && xrFrame && frame.render);
        nativevrs::PairScope vrs(xrFrame && frame.render, eyes[0].camera, eyes[1].camera, fovs, eyes[0].native);
        const std::array dlssEyes{dlss::EyeCamera{eyes[0].camera, eyes[0].hd},
                                  dlss::EyeCamera{eyes[1].camera, eyes[1].hd}};
        dlss::Scope upscaling(xrFrame && frame.render ? pipeline : nullptr, dlssEyes, static_cast<uint32_t>(frame.id));
        originalRender(pipeline,context,eyeList,info);times.nativeReturn=xr::TraceTimestamp();
    }
    times.scopeDone=xr::TraceTimestamp();shadowcull::End();
    if(!desktoprender::KeepAfterRender(mirrorDesktop,eyeMask)){skipDesktopWorld=false;Log("Desktop omission produced an incomplete eye pair; restoring native desktop world rendering");}
    if(firstRender){firstRender=false;Log("First native eye list returned endEyeMask=%u",eyeMask);}
    ui::Render(context,camera,frame.id,origin,originYaw);
    times.uiDone=xr::TraceTimestamp();environmentWarmup.Complete(environmentKey,unityFrame,!mirrorDesktop,eyeMask==3,uiReady);
    gpuTiming.Publish();
    times.published=xr::TraceTimestamp();xr::Publish(eyes[0].native,eyes[1].native,{frame.id,unityFrame,eyeMask},mirrorDesktop,times);issueEvent((void*)&PairRendered,(int)frame.id);
    if(captureFirst&&serial>=10){captureFirst=false;xr::RequestCapture();}
    if(GetTickCount64()-lastReport>5000){Log("Native same-frame pair=%llu unityFrame=%llu endEyeMask=%u source=%s camera=%p desktopCameras=%d/%d eyeMirror=%d HMDposes=%d base=(%.3f %.3f %.3f) clip=(%.3f %.1f)",frame.id,unityFrame,eyeMask,il::Text(il::Call(camera,"get_name")).c_str(),camera,renderedDesktop,count,mirrorDesktop,frame.render,basePos.x,basePos.y,basePos.z,nearZ,farZ);dlss::Report();lastReport=GetTickCount64();}
}
}
bool InstallCameraHooks(){
    firstperson::Initialize();
    menushortcuts::Initialize();
    const bool postfxAvailable = postfx::Install();
    if(!postfxAvailable)Log("VR depth-of-field suppression unavailable; original effects retained");
    if(!gamepadkeys::Initialize())Log("Gamepad stick-click shortcuts unavailable; F2/F5 remain available");
    if(!nativeui::Install())Log("Native UI pass capture unavailable; standard overlay remains available");
    if(!fogcards::Install())Log("Fog-card suppression unavailable; original scene effects retained");
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";force=GetPrivateProfileIntW(L"Debug",L"ForceStereoWithoutHeadset",0,ini.c_str())!=0;captureFirst=GetPrivateProfileIntW(L"Debug",L"CaptureFirstPair",0,ini.c_str())!=0;menu=GetPrivateProfileIntW(L"UI",L"StartInMenu",0,ini.c_str())!=0;
    skipDesktopWorld=GetPrivateProfileIntW(L"Performance",L"SkipDesktopWorld",1,ini.c_str())!=0;
    levelWarmupConfigured = GetPrivateProfileIntW(L"Performance", L"FirstPersonWarmupByLevel", 0, ini.c_str()) != 0;
    levelWarmupEnabled = levelWarmupConfigured;
    if (levelWarmupConfigured)
        Log("First-person warmup by level enabled (Ctrl+F11 compares)");
    guardDesktopLimits=GetPrivateProfileIntW(L"Performance",L"GuardDesktopLimits",1,ini.c_str())!=0;
    colorOnlyEyeTargets=GetPrivateProfileIntW(L"Performance",L"ColorOnlyEyeTargets",0,ini.c_str())!=0;
    worldCullConfigured=GetPrivateProfileIntW(L"Performance",L"ShareWorldCull",0,ini.c_str())!=0;
    shareWorldCull=worldCullConfigured;
    sharedShadows=GetPrivateProfileIntW(L"Shadows",L"SharedCamera",1,ini.c_str())!=0;shadowAvailable=shadowcull::Install(worldCullConfigured);Log("Shared shadow reference requested=%d available=%d (F6 compares)",sharedShadows,shadowAvailable);
    wchar_t scaleText[64]{};GetPrivateProfileStringW(L"Tracking",L"WorldScale",L"1.0",scaleText,64,ini.c_str());worldScale=std::clamp((float)_wtof(scaleText),.01f,100.f);if(!std::isfinite(worldScale))return false;
    auto objectClass=il::Class("UnityEngine","Object");auto field=objectClass?il::class_get_field_from_name(objectClass,"m_CachedPtr"):nullptr;if(!field||il::Type(il::field_get_type(field))!="System.IntPtr")return false;cachedPointerOffset=il::field_get_offset(field);if(cachedPointerOffset!=sizeof(il::Object))return false;
    uint32_t align{};auto contextClass=il::Class("UnityEngine.Rendering","ScriptableRenderContext");if(!contextClass||il::class_value_size(contextClass,&align)!=sizeof(void*)){Log("ScriptableRenderContext ABI mismatch");return false;}
    resetCulling=(void(*)(void*))il::resolve_icall("UnityEngine.Camera::ResetCullingMatrix");resetView=(void(*)(void*))il::resolve_icall("UnityEngine.Camera::ResetWorldToCameraMatrix");
    for(auto binding:{resetCulling,resetView}){MEMORY_BASIC_INFORMATION region{};if(!binding||!VirtualQuery((void*)binding,&region,sizeof(region))||region.AllocationBase!=GetModuleHandleW(L"UnityPlayer.dll")||!(region.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))){Log("Required native camera reset binding unavailable");return false;}}
    Log("Verified native camera reset bindings culling=%p view=%p; stripped managed wrappers bypassed",resetCulling,resetView);
    getMain=il::Exact("UnityEngine","Camera","get_main");getFrame=il::Exact("UnityEngine","Time","get_frameCount");issueEvent=(void(*)(void*,int))il::resolve_icall("UnityEngine.GL::GLIssuePluginEvent");
    auto render=il::Exact("UnityEngine.Rendering.HighDefinition","HDRenderPipeline","Render",{"UnityEngine.Rendering.ScriptableRenderContext","System.Collections.Generic.List<UnityEngine.Camera>"});auto end=il::Exact("UnityEngine.Rendering","RenderPipelineManager","EndCameraRendering",{"UnityEngine.Rendering.ScriptableRenderContext","UnityEngine.Camera"});
    auto renderPointer=il::Pointer(render),endPointer=il::Pointer(end);if(!renderPointer||!endPointer||!getMain||!getFrame||!issueEvent)return false;
    auto pipelineClass=il::Class("UnityEngine.Rendering.HighDefinition","HDRenderPipeline");void* nested{};void* requestClass{};
    while(auto candidate=il::class_get_nested_types(pipelineClass,&nested))if(!strcmp(il::class_get_name(candidate),"RenderRequest"))requestClass=candidate;
    auto requestField=requestClass?il::class_get_field_from_name(requestClass,"hdCamera"):nullptr;auto hdClass=il::Class("UnityEngine.Rendering.HighDefinition","HDCamera");hdCameraField=hdClass?il::class_get_field_from_name(hdClass,"camera"):nullptr;
    auto endRequest=il::Exact(pipelineClass,"EndRenderRequest",{"UnityEngine.Rendering.HighDefinition.HDRenderPipeline.RenderRequest&","UnityEngine.Rendering.CommandBuffer"});auto requestPointer=il::Pointer(endRequest);
    if(!requestClass||!requestField||!hdCameraField||!requestPointer||il::Type(il::field_get_type(requestField))!="UnityEngine.Rendering.HighDefinition.HDCamera"||il::Type(il::field_get_type(hdCameraField))!="UnityEngine.Camera"||il::field_get_offset(requestField)<sizeof(il::Object)||il::class_value_size(requestClass,&align)<16){Log("Render request completion ABI unavailable");return false;}
    requestCameraOffset=il::field_get_offset(requestField)-sizeof(il::Object);if(requestCameraOffset!=0){Log("Unexpected first render-request camera field offset=%zu",requestCameraOffset);return false;}
    auto requestHook=MH_CreateHook(requestPointer,&EndRequest,(void**)&originalEndRequest);if(requestHook!=MH_OK||MH_EnableHook(requestPointer)!=MH_OK)return false;
    Log("Native request completion hook=%p requestSize=%d unboxedHDCameraOffset=%zu HDCamera.cameraOffset=%zu",requestPointer,il::class_value_size(requestClass,&align),requestCameraOffset,il::field_get_offset(hdCameraField));
    const bool tracePhases = GetPrivateProfileIntW(L"Debug", L"FrameTrace", 0, ini.c_str()) &&
        GetPrivateProfileIntW(L"Debug", L"HdrpPhaseTrace", 0, ini.c_str());
    const bool vrsPass = nativevrs::Install(pipelineClass, requestClass, hdCameraField);
    const bool profileGpu = GetPrivateProfileIntW(L"Debug", L"GpuPassTrace", 0, ini.c_str()) != 0;
    const bool gpuPass = profileGpu && gpupasstrace::Install(requestClass, hdCameraField);
    bool renderRequest{};
    if (tracePhases || vrsPass || gpuPass)
        renderRequest = hdrptiming::Install(pipelineClass, requestClass, contextClass, postfxAvailable, tracePhases);
    nativevrs::SetRequestBinding(vrsPass && renderRequest);
    gpupasstrace::EnableRequests(gpuPass && renderRequest);
    if (profileGpu)
        Log("GPU pass trace bindings pass=%d eyeRequest=%d", gpuPass, renderRequest);
    Log("GBuffer VRS bindings pass=%d eyeRequest=%d (off by default, Ctrl+F8 compares)", vrsPass, renderRequest);
    dlss::Install();
    ConfigureGc(ini);
    auto a=MH_CreateHook(endPointer,&EndCamera,(void**)&originalEnd);auto b=MH_CreateHook(renderPointer,&Render,(void**)&originalRender);if(a!=MH_OK||b!=MH_OK){Log("HDRP hook creation failure %d/%d",a,b);return false;}
    auto c=MH_EnableHook(endPointer);auto d=MH_EnableHook(renderPointer);Log("HDRP hooks=%d/%d render=%p end=%p cachedPtr=%zu contextSize=%zu worldScale=%.3f diagnosticFixedPose=%d",c,d,renderPointer,endPointer,cachedPointerOffset,sizeof(void*),worldScale,force);return c==MH_OK&&d==MH_OK;
}
