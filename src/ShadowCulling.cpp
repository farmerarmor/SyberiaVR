#include "ShadowCulling.h"
#include "ShadowProperties.h"
#include "StereoWorldCull.h"
#include "Il2Cpp.h"
#include "VRMath.h"
#include <MinHook.h>
#include <array>
#include <algorithm>
#include <intrin.h>
namespace shadowcull {namespace {
using GetParameters=bool(*)(void*,bool,void*,int);
using NativeCull=void(*)(void*,void*,void*);
using Directional=bool(*)(void*,int,int,int,const Vec3*,int,float,Matrix*,Matrix*,void*);
using ManagedCull=void*(*)(void*,void*,const void*,void*);
GetParameters original{};NativeCull nativeCull{};Directional directional{};
ManagedCull originalWorldCull{};
const void* hdrpWorldCullReturn{};
std::array<uint8_t,ParameterSize> common{};
void* eyes[2]{};int cameraIDs[2]{};void* cullingPointers[2]{};
bool installed{},active{},observing{};DWORD owner{};unsigned patched[2]{},computed[2]{};uint64_t reportAt{};
struct Cascade {bool valid{};int light{},cascade{},resolution{};Matrix view{},projection{};float sphere[4]{};};
Cascade cascades[2][4];float maximumViewDelta{},maximumProjectionDelta{},maximumSphereDelta{};unsigned compared{};
struct WorldFrame {
    worldcull::Parameters eyeParameters[2]{};
    worldcull::FrameResult cached;
    bool seen[2]{}, active{}, reused{};
    unsigned culled{}, reusedCount{}, rejected{};
};
thread_local WorldFrame world;

bool Get(void* camera,bool stereo,void* parameters,int bytes){
    bool result=original(camera,stereo,parameters,bytes);
    if(result&&active&&!stereo&&GetCurrentThreadId()==owner)for(int eye=0;eye<2;++eye)if(camera==eyes[eye]){
        if(CopyGeometry(parameters,bytes,common.data(),common.size())) {
            ++patched[eye];
            if (world.active) {
                std::memcpy(world.eyeParameters[eye].data(), parameters, ParameterSize);
                world.seen[eye] = true;
            }
        }
        break;
    }return result;
}

void* CullWorld(void* output, void* context, const void* parameters, void* method) {
    if (!world.active || world.reused || _ReturnAddress() != hdrpWorldCullReturn || !output || !context || !parameters)
        return originalWorldCull(output, context, parameters, method);

    const auto id = worldcull::Read<int>(parameters, worldcull::CameraId);
    const int eye = id && id == cameraIDs[0] ? 0 : id && id == cameraIDs[1] ? 1 : -1;
    if (eye < 0) return originalWorldCull(output, context, parameters, method);

    auto inputs = static_cast<const uint8_t*>(parameters);
    alignas(16) worldcull::Parameters unionParameters;
    auto* nativeContext = worldcull::Read<void*>(context, 0);
    if (!nativeContext || !world.seen[eye] || !worldcull::SameFrustum(inputs, world.eyeParameters[eye].data()) ||
        !worldcull::BuildParameters(inputs, common, unionParameters)) {
        ++world.rejected;
        return originalWorldCull(output, context, parameters, method);
    }

    if (const auto* reused = world.cached.Reuse(eye, nativeContext, unionParameters)) {
        std::memcpy(output, reused->data(), sizeof(*reused));
        world.reused = true;
        ++world.reusedCount;
        return output;
    }
    if (eye != 0) {
        ++world.rejected;
        return originalWorldCull(output, context, parameters, method);
    }

    auto* result = originalWorldCull(output, context, unionParameters.data(), method);
    if (result == output) {
        worldcull::Results values{};
        std::memcpy(values.data(), output, sizeof(values));
        world.cached.Record(eye, nativeContext, unionParameters, values);
    }
    ++world.culled;
    return result;
}
void Cull(void* parameters,void* context,void* results){
    int eye=-1;if(observing&&GetCurrentThreadId()==owner&&parameters&&results){int id{};memcpy(&id,(char*)parameters+PropertyOffset+968+8,4);for(int i=0;i<2;++i)if(cameraIDs[i]&&id==cameraIDs[i])eye=i;}
    nativeCull(parameters,context,results);if(eye>=0)cullingPointers[eye]=*(void**)results;
}
bool Compute(void* culling,int light,int cascade,int count,const Vec3* ratios,int resolution,float nearOffset,Matrix* view,Matrix* projection,void* split){
    bool result=directional(culling,light,cascade,count,ratios,resolution,nearOffset,view,projection,split);
    if(!result||!observing||GetCurrentThreadId()!=owner||world.reused||cascade<0||cascade>=4||!view||!projection||!split)return result;
    int eye=-1;for(int i=0;i<2;++i)if(cullingPointers[i]==culling)eye=i;if(eye<0)return result;
    auto& sample=cascades[eye][cascade];sample={true,light,cascade,resolution,*view,*projection,{}};memcpy(sample.sphere,(char*)split+164,16);++computed[eye];
    auto& other=cascades[1-eye][cascade];if(other.valid&&other.light==light&&other.resolution==resolution){
        for(int i=0;i<16;++i){maximumViewDelta=std::max(maximumViewDelta,std::abs(view->m[i]-other.view.m[i]));maximumProjectionDelta=std::max(maximumProjectionDelta,std::abs(projection->m[i]-other.projection.m[i]));}
        for(int i=0;i<4;++i)maximumSphereDelta=std::max(maximumSphereDelta,std::abs(sample.sphere[i]-other.sphere[i]));++compared;
    }return result;
}
bool Offset(void* cls,const char* name,size_t expected,const char* type=nullptr){auto f=cls?il::class_get_field_from_name(cls,name):nullptr;return f&&il::field_get_offset(f)==expected+sizeof(il::Object)&&(!type||il::Type(il::field_get_type(f))==type);}
bool Native(void* target){MEMORY_BASIC_INFORMATION m{};return target&&VirtualQuery(target,&m,sizeof(m))&&m.AllocationBase==GetModuleHandleW(L"UnityPlayer.dll");}

bool InstallWorldCull(void* parameters, void* results) {
    using namespace worldcull;
    auto context = il::Class("UnityEngine.Rendering", "ScriptableRenderContext");
    auto lod = il::Class("UnityEngine.Rendering", "LODParameters");
    uint32_t align{};
    if (!context || !lod || il::class_value_size(context, &align) != sizeof(void*) ||
        il::class_value_size(lod, &align) != 28 || !Offset(context, "m_Ptr", 0, "System.IntPtr") ||
        !Offset(results, "m_AllocationInfo", 8, "UnityEngine.Rendering.CullingAllocationInfo*") ||
        !Offset(parameters, "m_IsOrthographic", Orthographic, "System.Int32") ||
        !Offset(parameters, "m_LODParameters", Lod) || !Offset(lod, "m_CameraPosition", LodPosition-Lod, "UnityEngine.Vector3") ||
        !Offset(parameters, "m_CullingPlanes", Planes) || !Offset(parameters, "m_CullingPlaneCount", PlaneCount, "System.Int32") ||
        !Offset(parameters, "m_CullingMask", Mask, "System.UInt32") || !Offset(parameters, "m_SceneMask", SceneMask, "System.UInt64") ||
        !Offset(parameters, "m_ViewID", ViewId, "System.UInt64") ||
        !Offset(parameters, "m_LayerFarCullDistances", LayerDistances) || !Offset(parameters, "m_CullingMatrix", CullMatrix, "UnityEngine.Matrix4x4") ||
        !Offset(parameters, "m_Origin", Origin, "UnityEngine.Vector3") || !Offset(parameters, "m_ShadowDistance", ShadowDistance, "System.Single") ||
        !Offset(parameters, "m_CullingOptions", Options, "UnityEngine.Rendering.CullingOptions") ||
        !Offset(parameters, "m_maximumVisibleLights", MaximumLights, "System.Int32"))
        return false;

    auto assembly = reinterpret_cast<const uint8_t*>(GetModuleHandleW(L"GameAssembly.dll"));
    auto wrapper = il::Exact(context, "Cull", {"UnityEngine.Rendering.ScriptableCullingParameters&"});
    auto target = il::Pointer(wrapper);
    if (!assembly || !target || target != assembly + 0x1E3DF00 ||
        il::Type(il::method_get_return_type(wrapper)) != "UnityEngine.Rendering.CullingResults")
        return false;

    // This is HDRP TryCull's world cull. The custom-pass cull uses another call
    // site and retains its own filters and renderers.
    constexpr uint8_t call[] = {0xE8, 0xDD, 0x39, 0x2A, 0x00};
    const auto* site = assembly + 0x1B9A51E;
    if (std::memcmp(site, call, sizeof(call))) return false;
    hdrpWorldCullReturn = site + sizeof(call);
    if (MH_CreateHook(target, &CullWorld, reinterpret_cast<void**>(&originalWorldCull)) != MH_OK)
        return false;
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    originalWorldCull = nullptr;
    return false;
}
}
bool Install(bool shareWorld){
    auto parameters=il::Class("UnityEngine.Rendering","ScriptableCullingParameters"),properties=il::Class("UnityEngine.Rendering","CameraProperties"),core=il::Class("UnityEngine.Rendering","CoreCameraValues"),split=il::Class("UnityEngine.Rendering","ShadowSplitData"),results=il::Class("UnityEngine.Rendering","CullingResults");uint32_t align{};
    if(!parameters||!properties||!core||!split||!results||il::class_value_size(parameters,&align)!=ParameterSize||il::class_value_size(properties,&align)!=PropertySize||il::class_value_size(core,&align)!=12||il::class_value_size(split,&align)!=252||il::class_value_size(results,&align)!=16||
       !Offset(parameters,"m_CameraProperties",PropertyOffset,"UnityEngine.Rendering.CameraProperties")||!Offset(properties,"rendererCount",624,"System.UInt32")||!Offset(properties,"coreCameraValues",968,"UnityEngine.Rendering.CoreCameraValues")||!Offset(properties,"cameraType",980,"System.UInt32")||!Offset(core,"instanceID",8,"System.Int32")||!Offset(split,"m_CullingSphere",164,"UnityEngine.Vector4")||!Offset(results,"ptr",0,"System.IntPtr")){
        Log("Shared shadow setup rejected: exact-build value layout differs");return false;
    }
    auto method=il::Exact("UnityEngine","Camera","GetCullingParameters_Internal",{"UnityEngine.Camera","System.Boolean","UnityEngine.Rendering.ScriptableCullingParameters&","System.Int32"});
    auto get=il::resolve_icall("UnityEngine.Camera::GetCullingParameters_Internal");if(!method||!Native(get))return false;
    auto create=MH_CreateHook(get,&Get,(void**)&original);auto enable=create==MH_OK?MH_EnableHook(get):MH_ERROR_NOT_CREATED;installed=create==MH_OK&&enable==MH_OK;
    Log("Shared shadow camera hook=%d/%d parameters=%zu cameraProperties=%zu",create,enable,ParameterSize,PropertySize);if(!installed)return false;
    auto cull=il::resolve_icall("UnityEngine.Rendering.ScriptableRenderContext::Internal_Cull_Injected");auto compute=il::resolve_icall("UnityEngine.Rendering.CullingResults::ComputeDirectionalShadowMatricesAndCullingPrimitives_Injected");
    auto computeMethod=il::Exact(results,"ComputeDirectionalShadowMatricesAndCullingPrimitives_Injected",{"System.IntPtr","System.Int32","System.Int32","System.Int32","UnityEngine.Vector3&","System.Int32","System.Single","UnityEngine.Matrix4x4&","UnityEngine.Matrix4x4&","UnityEngine.Rendering.ShadowSplitData&"});
    if(Native(cull)&&Native(compute)&&computeMethod){auto a=MH_CreateHook(cull,&Cull,(void**)&nativeCull),b=MH_CreateHook(compute,&Compute,(void**)&directional);auto c=a==MH_OK?MH_EnableHook(cull):a;auto d=b==MH_OK?MH_EnableHook(compute):b;Log("Read-only shadow cascade comparison hooks=%d/%d %d/%d",a,c,b,d);}
    if (shareWorld) Log("Same-frame world cull reuse available=%d (Ctrl+F6 compares)", InstallWorldCull(parameters, results));
    return true;
}
bool Prepare(void* commonCamera,void* leftCamera,void* rightCamera,bool enabled,bool shareWorld){
    active=false;observing=installed&&leftCamera&&rightCamera;owner=GetCurrentThreadId();void* next[]={leftCamera,rightCamera};for(int i=0;i<2;++i){if(eyes[i]!=next[i])cameraIDs[i]=next[i]?il::Value<int>(il::Call(next[i],"GetInstanceID")):0;eyes[i]=next[i];cullingPointers[i]=nullptr;for(auto& s:cascades[i])s.valid=false;}
    if(installed&&enabled&&commonCamera&&leftCamera&&rightCamera)active=original(commonCamera,false,common.data(),(int)common.size());
    world.cached.Reset();
    world.seen[0] = world.seen[1] = world.reused = false;
    world.active = active && shareWorld && originalWorldCull && cameraIDs[0] && cameraIDs[1];
    return active;
}
void InvalidateWorldReuse() {
    world.active = false;
    world.cached.Reset();
}
void End(){
    InvalidateWorldReuse();
    if (originalWorldCull && GetTickCount64() >= reportAt) {
        Log("Stereo world culls run=%u reused=%u fallback=%u", world.culled, world.reusedCount, world.rejected);
        world.culled = world.reusedCount = world.rejected = 0;
    }
    bool prepared=active;active=observing=false;if(GetTickCount64()>=reportAt){Log("Shared shadow camera prepared=%d appliedLeft=%u appliedRight=%u nativeCascadeSamples=%u/%u compared=%u maxViewDelta=%.8g maxProjectionDelta=%.8g maxSphereDelta=%.8g",prepared,patched[0],patched[1],computed[0],computed[1],compared,maximumViewDelta,maximumProjectionDelta,maximumSphereDelta);patched[0]=patched[1]=computed[0]=computed[1]=compared=0;maximumViewDelta=maximumProjectionDelta=maximumSphereDelta=0;reportAt=GetTickCount64()+5000;}
}
}
