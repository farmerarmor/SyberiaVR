#include "NativeUIPasses.h"
#include "Il2Cpp.h"
#include "FirstPersonControls.h"
#include <MinHook.h>
#include <algorithm>

namespace nativeui {namespace {
struct Pass {void* object{};bool captured{};};std::vector<Pass> passes;
void* eyes[2]{};void* source{};void* target{};uisizing::Size size{};uisizing::Rect restoreRect{};
void* executeMethod{};void* setTarget{};void* setViewport{};void* restoreTarget{};void* clearField{};void* cameraField{};void* lastViewField{};
size_t commandOffset{},cameraOffset{};int clearNone{};bool installed{},enabled=true,active{};thread_local bool replay{};DWORD owner{};uint64_t pair{},reportAt{};unsigned captured{},skipped[2]{},failures{};
bool gameplayMarkers=true,trackedGameplay{};unsigned nativeEyes[2]{};
void(*original)(void*,void*,void*);
void* Field(void* object,const char* name,const char* type){for(auto c=object?((il::Object*)object)->klass:nullptr;c;c=il::class_get_parent(c))if(auto f=il::class_get_field_from_name(c,name))return !(il::field_get_flags(f)&0x10)&&il::Type(il::field_get_type(f))==type?f:nullptr;return nullptr;}
template<class T>T Read(void* object,const char* name,const char* type){T v{};if(auto f=Field(object,name,type))il::field_get_value(object,f,&v);return v;}
bool Invoke(void* m,void* self,void** args){bool ok{};il::Invoke(m,self,args,&ok);return ok;}
void Execute(void* self,void* context,void* info){
    if(replay||!active||GetCurrentThreadId()!=owner){original(self,context,info);return;}
    auto found=std::find_if(passes.begin(),passes.end(),[&](const Pass& p){return p.object==self;});
    if(found==passes.end()){original(self,context,info);return;}
    void* hd{};memcpy(&hd,(char*)context+cameraOffset,sizeof(hd));void* camera{};if(hd)il::field_get_value(hd,cameraField,&camera);
    // World-space gameplay markers need the eye camera's own full projection
    // and culling. Capturing these into the desktop-sized menu panel clips
    // them at that panel's frustum while the player walks or turns.
    // Native lookup/scripted modes still use the accepted menu capture below.
    if(trackedGameplay){for(int i=0;i<2;++i)if(camera==eyes[i])++nativeEyes[i];original(self,context,info);return;}
    for(int i=0;i<2;++i)if(camera==eyes[i]&&found->captured){++skipped[i];return;}
    original(self,context,info);if(camera!=source)return;
    bool previous=il::failed;il::failed=false;void* commands{};memcpy(&commands,(char*)context+commandOffset,sizeof(commands));
    uisizing::Rect viewport{0,0,(float)size.width,(float)size.height};void* bindArgs[]={il::object_unbox(target)};void* viewportArgs[]={&viewport};
    bool bound=commands&&Invoke(setTarget,commands,bindArgs)&&Invoke(setViewport,commands,viewportArgs),drawn{};
    if(bound){replay=true;void* args[]={context};drawn=Invoke(executeMethod,self,args);replay=false;}
    // Restore the original HDRP camera/custom buffers without clearing them.
    int savedClear{};il::field_get_value(self,clearField,&savedClear);il::field_set_value(self,clearField,&clearNone);
    void* restoreArgs[]={commands};bool restored=commands&&Invoke(restoreTarget,self,restoreArgs);il::field_set_value(self,clearField,&savedClear);
    void* rectArgs[]={&restoreRect};restored=commands&&Invoke(setViewport,commands,rectArgs)&&restored;
    found->captured=bound&&drawn&&restored&&!il::failed;if(found->captured)++captured;else ++failures;
    il::failed=previous;
}
}
bool Install(){
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";enabled=GetPrivateProfileIntW(L"UI",L"CaptureNativePasses",1,ini.c_str())!=0;
    gameplayMarkers=GetPrivateProfileIntW(L"UI",L"GameplayMarkersInEyes",1,ini.c_str())!=0;
    auto ctx=il::Class("UnityEngine.Rendering.HighDefinition","CustomPassContext"),base=il::Class("UnityEngine.Rendering.HighDefinition","CustomPass"),draw=il::Class("UnityEngine.Rendering.HighDefinition","DrawRenderersCustomPass");uint32_t align{};
    int bytes=ctx?il::class_value_size(ctx,&align):0;auto cmd=ctx?il::class_get_field_from_name(ctx,"cmd"):nullptr;auto hd=ctx?il::class_get_field_from_name(ctx,"hdCamera"):nullptr;
    if(bytes!=3064||!cmd||!hd||il::Type(il::field_get_type(cmd))!="UnityEngine.Rendering.CommandBuffer"||il::Type(il::field_get_type(hd))!="UnityEngine.Rendering.HighDefinition.HDCamera"||il::field_get_offset(cmd)<sizeof(il::Object)||il::field_get_offset(hd)<sizeof(il::Object))return false;
    commandOffset=il::field_get_offset(cmd)-sizeof(il::Object);cameraOffset=il::field_get_offset(hd)-sizeof(il::Object);if(commandOffset+sizeof(void*)>bytes||cameraOffset+sizeof(void*)>bytes)return false;
    auto hdc=il::Class("UnityEngine.Rendering.HighDefinition","HDCamera");cameraField=hdc?il::class_get_field_from_name(hdc,"camera"):nullptr;
    auto flat=il::Class("Virtuallyz.Syberia.InOut.Flat","FlatView");lastViewField=flat?il::class_get_field_from_name(flat,"<LastInstance>k__BackingField"):nullptr;
    executeMethod=il::Exact(draw,"Execute",{"UnityEngine.Rendering.HighDefinition.CustomPassContext"});auto pointer=il::Pointer(executeMethod);
    setTarget=il::Exact("UnityEngine.Rendering","CommandBuffer","SetRenderTarget",{"UnityEngine.Rendering.RenderTargetIdentifier"});setViewport=il::Exact("UnityEngine.Rendering","CommandBuffer","SetViewport",{"UnityEngine.Rect"});restoreTarget=il::Exact(base,"SetCustomPassTarget",{"UnityEngine.Rendering.CommandBuffer"});clearField=base?il::class_get_field_from_name(base,"clearFlags"):nullptr;
    auto cf=il::Class("UnityEngine.Rendering","ClearFlag");auto none=cf?il::class_get_field_from_name(cf,"None"):nullptr;if(none)il::field_static_get_value(none,&clearNone);
    if(!pointer||!cameraField||il::Type(il::field_get_type(cameraField))!="UnityEngine.Camera"||!lastViewField||!setTarget||!setViewport||!restoreTarget||!clearField||il::Type(il::field_get_type(clearField))!="UnityEngine.Rendering.ClearFlag"||!none)return false;
    auto a=MH_CreateHook(pointer,&Execute,(void**)&original);auto b=a==MH_OK?MH_EnableHook(pointer):a;installed=a==MH_OK&&b==MH_OK;
    Log("Native UI pass capture hook=%d/%d enabled=%d context=%d cmdOffset=%zu hdOffset=%zu; F9 compares",a,b,enabled,bytes,commandOffset,cameraOffset);return installed;
}
void SetEyes(void* left,void* right){eyes[0]=left;eyes[1]=right;}
void Begin(void* camera,void* identifier,uisizing::Size dimensions,uisizing::Rect viewport,uint64_t frame){
    active=false;passes.clear();if(!installed||!enabled||!camera||!identifier||!uisizing::Valid(dimensions))return;
    trackedGameplay=gameplayMarkers&&fpcontrols::IsGameplayActive();
    void* view{};il::field_static_get_value(lastViewField,&view);auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto volumes=Read<il::Array*>(refs,"UICustomPasses","UnityEngine.Rendering.HighDefinition.CustomPassVolume[]");if(!volumes||volumes->length>32)return;
    for(uintptr_t i=0;i<volumes->length;++i){auto volume=volumes->items[i];auto list=Read<void*>(volume,"customPasses","System.Collections.Generic.List<UnityEngine.Rendering.HighDefinition.CustomPass>");int count=list?il::Value<int>(il::Call(list,"get_Count")):0;if(count<0||count>32)continue;for(int j=0;j<count;++j){void* args[]={&j};auto p=il::Call(list,"get_Item",{"System.Int32"},args);if(p&&il::Exact(((il::Object*)p)->klass,"Execute",{"UnityEngine.Rendering.HighDefinition.CustomPassContext"})==executeMethod&&std::none_of(passes.begin(),passes.end(),[&](const Pass& old){return old.object==p;}))passes.push_back({p,false});}}
    source=camera;target=identifier;size=dimensions;restoreRect=viewport;pair=frame;owner=GetCurrentThreadId();active=!passes.empty();
}
void End(){active=false;if(installed&&GetTickCount64()>=reportAt){Log("Native UI capture pair=%llu passes=%zu captured=%u eyeCopiesAvoided=%u/%u failures=%u enabled=%d gameplayMarkers=%d nativeEyePasses=%u/%u",pair,passes.size(),captured,skipped[0],skipped[1],failures,enabled,trackedGameplay,nativeEyes[0],nativeEyes[1]);captured=skipped[0]=skipped[1]=nativeEyes[0]=nativeEyes[1]=failures=0;reportAt=GetTickCount64()+5000;}}
void Toggle(){enabled=!enabled;Log("F9 native UI pass capture=%d available=%d",enabled,installed);}
void ToggleGameplayMarkers(){gameplayMarkers=!gameplayMarkers;Log("F10 gameplay markers in tracked eyes=%d (lookup/menu capture retained)",gameplayMarkers);}
bool GameplayMarkersInEyes(){return active&&trackedGameplay;}
}
