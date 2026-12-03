#include "FirstPerson.h"
#include "FirstPersonControls.h"
#include "FirstPersonHandoff.h"
#include "NativeCameraReturn.h"
#include "ScriptedCameraContext.h"
#include "Il2Cpp.h"
#include "VRMath.h"
#include <MinHook.h>
#include <cmath>

namespace firstperson {namespace {
void* lastViewField{};void* firstField{};void* lockedField{};
uint32_t cameraRoot{},controlledViewRoot{};bool available{},wanted=true,hideBody=true,activeNow{};uint64_t reportAt{},bodyReportAt{};
CameraHandoff handoff;
thread_local bool cameraChangeInProgress{};
struct BodyLayer {uint32_t root{};int saved{},hidden{};};
std::vector<BodyLayer> bodyLayers;
void* Field(void* object,const char* name,const char* type){
    if(!object)return nullptr;
    for(auto cls=((il::Object*)object)->klass;cls;cls=il::class_get_parent(cls))if(auto field=il::class_get_field_from_name(cls,name)){
        if((il::field_get_flags(field)&0x10)||il::Type(il::field_get_type(field))!=type)return nullptr;return field;
    }return nullptr;
}
template<class T>T Read(void* object,const char* name,const char* type){T result{};if(auto field=Field(object,name,type))il::field_get_value(object,field,&result);return result;}
void* Static(void* field){void* result{};if(field)il::field_static_get_value(field,&result);return result;}
bool Alive(void* object){
    if(!object)return false;auto method=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});void* args[]={object};bool ok{};auto result=il::Invoke(method,nullptr,args,&ok);return ok&&il::Value<bool>(result);
}
bool NativeAsking(){auto list=Static(firstField);if(!list)return false;bool ok{};auto value=il::Call(list,"get_IsBeingAsked",{},nullptr,&ok);return ok&&il::Value<bool>(value);}
bool CameraActive(void* camera){return Alive(camera)&&il::Value<bool>(il::Call(camera,"IsActive"));}
int CameraPriority(void* camera){auto vcam=Read<void*>(camera,"vCam","Cinemachine.CinemachineVirtualCameraBase");return Alive(vcam)?il::Value<int>(il::Call(vcam,"get_Priority")):-1;}
bool NativeCamera(void* view,void* camera,CameraHandoff::Action action){
    if(action==CameraHandoff::Action::None)return true;
    if(cameraChangeInProgress||!Alive(view)||!Alive(camera))return false;
    // Releasing a mod lease must run even when CameraPosition.IsActive is false:
    // the higher-priority virtual camera can still be the brain's live camera.
    bool native=action==CameraHandoff::Action::Acquire||NativeAsking(),ok{};
    struct Scope {
        Scope(){cameraChangeInProgress=true;}
        ~Scope(){cameraChangeInProgress=false;}
    } scope;
    void* args[]={&native};il::Call(view,"OnFirstPersonAskingChanged",{"System.Boolean"},args,&ok);
    handoff.Applied(action,ok);
    Log("First-person camera handoff=%s nativeRequested=%d success=%d nativePriority=%d selectedFirst=%d",action==CameraHandoff::Action::Acquire?"acquire":"release",native,ok,CameraPriority(camera),CameraActive(camera));
    return ok;
}

void* inspectionZoneClass{};
void* interactionModuleField{};
void* activatedElementField{};
void* deactivatePreventersField{};
void* previousInspectionCameraField{};
void* zoneActiveGetter{};
void(*originalActivateInspection)(void*,void*);
bool inspectionHandoffInstalled{};
thread_local unsigned inspectionActivationDepth{};

void ActivateInspection(void* zone,void* info){
    struct Scope {
        Scope(){++inspectionActivationDepth;}
        ~Scope(){--inspectionActivationDepth;}
    } scope;
    void* releasedFirst{};
    if(inspectionActivationDepth==1){
        fpcontrols::SuspendForInspection(true);
        activeNow=false;
        const bool previousFailure=il::failed;
        il::failed=false;
        auto view=controlledViewRoot?il::gchandle_get_target(controlledViewRoot):nullptr;
        auto first=cameraRoot?il::gchandle_get_target(cameraRoot):nullptr;
        // ActivableCameraZone snapshots CameraPosition.Current on entry.
        // Relinquish it here, before the native zone can save the VR camera.
        auto action=handoff.BeforeInspection(NativeAsking(),cameraChangeInProgress);
        if(action==CameraHandoff::Action::Release&&Alive(view)&&Alive(first)){
            auto level=Read<void*>(view,"<level>k__BackingField","Virtuallyz.Syberia.Core._World.Level");
            if(NativeCamera(view,first,action)){
                nativecamera::RestoreBeforeInspection(view,level,first);
                releasedFirst=first;
            }
        }
        il::failed=previousFailure;
    }
    originalActivateInspection(zone,info);
    if(releasedFirst){
        void* previous{};
        il::field_get_value(zone,previousInspectionCameraField,&previous);
        const char* returnCamera=previous==releasedFirst?"mod first person":previous?"native":"none";
        Log("Native inspection zone captured return camera=%s",returnCamera);
    }
}

void InitializeInspectionHandoff(){
    constexpr auto moduleType="Virtuallyz.Syberia.Core.Activables.ActivableLevelElementsModule";
    constexpr auto elementType="Virtuallyz.Syberia.Core.Activables.IActivableLevelElement";
    auto moduleClass=il::Class("Virtuallyz.Syberia.Core.Activables","ActivableLevelElementsModule");
    inspectionZoneClass=il::Class("Virtuallyz.Syberia.InOut.Flat.Cameras","ActivableCameraZone");
    if(!moduleClass||!inspectionZoneClass){
        Log("Native inspection camera handoff classes unavailable");
        return;
    }
    interactionModuleField=il::class_get_field_from_name(moduleClass,"Instance");
    activatedElementField=il::class_get_field_from_name(moduleClass,"currentActivatedElement");
    auto preventers=il::class_get_field_from_name(moduleClass,"DeactivatePreventers");
    if(preventers&&(il::field_get_flags(preventers)&0x10)&&
       il::Type(il::field_get_type(preventers))=="Virtuallyz.PreventersList<System.Object>")
        deactivatePreventersField=preventers;
    previousInspectionCameraField=il::class_get_field_from_name(inspectionZoneClass,"previousCamera");
    zoneActiveGetter=il::Exact(inspectionZoneClass,"get_IsZoneActivated");
    auto activate=il::Exact(inspectionZoneClass,"ActivateCamera");
    auto target=il::Pointer(activate);
    if(!interactionModuleField||!(il::field_get_flags(interactionModuleField)&0x10)||
       il::Type(il::field_get_type(interactionModuleField))!=moduleType||
       !activatedElementField||(il::field_get_flags(activatedElementField)&0x10)||
       il::Type(il::field_get_type(activatedElementField))!=elementType||
       !previousInspectionCameraField||(il::field_get_flags(previousInspectionCameraField)&0x10)||
       il::Type(il::field_get_type(previousInspectionCameraField))!="Virtuallyz.Syberia.InOut.Flat.Cameras.CameraPosition"||
       !zoneActiveGetter||il::Type(il::method_get_return_type(zoneActiveGetter))!="System.Boolean"||
       (il::method_get_flags(zoneActiveGetter,nullptr)&0x10)||
       !target||il::Type(il::method_get_return_type(activate))!="System.Void"||
       (il::method_get_flags(activate,nullptr)&0x10)){
        Log("Native inspection camera handoff metadata unavailable");
        return;
    }
    auto status=MH_CreateHook(target,&ActivateInspection,(void**)&originalActivateInspection);
    if(status==MH_OK){
        status=MH_EnableHook(target);
        if(status!=MH_OK)MH_RemoveHook(target);
    }
    inspectionHandoffInstalled=status==MH_OK;
    Log("Native inspection camera handoff hook=%d; yield before the zone records its return camera",status);
}

bool InspectionZoneActive(){
    if(!inspectionHandoffInstalled)return false;
    if(inspectionActivationDepth)return true;
    auto module=Static(interactionModuleField);
    void* element{};
    if(module)il::field_get_value(module,activatedElementField,&element);
    if(!element)return false;
    for(auto cls=((il::Object*)element)->klass;cls;cls=il::class_get_parent(cls))
        if(cls==inspectionZoneClass)
            return Alive(element)&&il::Value<bool>(il::Invoke(zoneActiveGetter,element));
    return false;
}

struct InspectionInteraction {void* element{};bool canClose{};};

InspectionInteraction ReadInspectionInteraction(void* level,bool gameplayAllowsClose){
    if(!inspectionHandoffInstalled||!level)return {};
    auto module=Static(interactionModuleField);
    if(!module||Read<void*>(module,"m_Level","Virtuallyz.Syberia.Core._World.Level")!=level)return {};
    void* element{};
    il::field_get_value(module,activatedElementField,&element);
    if(element||!gameplayAllowsClose)return {element,false};
    auto preventers=Static(deactivatePreventersField);
    bool read{};
    auto prevented=il::Call(preventers,"get_IsBeingPrevented",{},nullptr,&read);
    return {nullptr,read&&!il::Value<bool>(prevented)};
}

bool ReleaseCamera(){
    auto view=controlledViewRoot?il::gchandle_get_target(controlledViewRoot):nullptr;auto camera=cameraRoot?il::gchandle_get_target(cameraRoot):nullptr;bool ok=true;
    if(Alive(view)&&Alive(camera))ok=NativeCamera(view,camera,handoff.Plan(false,false));
    else handoff.Applied(CameraHandoff::Action::Release,true);
    if(!ok)return false;
    if(cameraRoot)il::gchandle_free(cameraRoot);if(controlledViewRoot)il::gchandle_free(controlledViewRoot);cameraRoot=controlledViewRoot=0;return ok;
}
bool SetCamera(void* view,void* camera,bool active,bool inspection){
    auto oldCamera=cameraRoot?il::gchandle_get_target(cameraRoot):nullptr;auto oldView=controlledViewRoot?il::gchandle_get_target(controlledViewRoot):nullptr;
    if(!active||oldCamera!=camera||oldView!=view)if(!ReleaseCamera())return false;
    if(!active)return true;if(!Alive(view)||!Alive(camera))return false;
    if(!cameraRoot){
        cameraRoot=il::gchandle_new(camera,false);controlledViewRoot=il::gchandle_new(view,false);
        if(!cameraRoot||!controlledViewRoot)return false;
    }
    return NativeCamera(view,camera,handoff.Plan(true,inspection));
}
bool BeingAsked(void* list){if(!list)return false;bool ok{};auto value=il::Call(list,"get_IsBeingAsked",{},nullptr,&ok);return ok&&il::Value<bool>(value);}
void Report(void* view,void* player,bool active,const char* reason){
    if(GetTickCount64()<reportAt)return;reportAt=GetTickCount64()+5000;
    auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto head=Read<void*>(player,"headTr","UnityEngine.Transform");auto camera=il::Invoke(il::Exact("UnityEngine","Camera","get_main"));
    Vec3 headPosition{},cameraPosition{};float distance=-1;
    if(Alive(head)&&Alive(camera)){
        auto transform=il::Call(camera,"get_transform");headPosition=il::Value<Vec3>(il::Call(head,"get_position"));cameraPosition=il::Value<Vec3>(il::Call(transform,"get_position"));
        auto delta=headPosition-cameraPosition;distance=std::sqrt(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z);
    }
    auto nativeCamera=Read<void*>(refs,"firstPlayerCameraPosition","Virtuallyz.Syberia.InOut.Flat.Cameras.PlayerCameraPosition");bool cameraActive=Alive(nativeCamera)&&il::Value<bool>(il::Call(nativeCamera,"IsActive"));
    auto renderers=Read<il::Array*>(refs,"bodyRenderers","UnityEngine.Renderer[]");unsigned enabledCount{};
    if(renderers&&renderers->length<128)for(uintptr_t i=0;i<renderers->length;++i)if(Alive(renderers->items[i])&&il::Value<bool>(il::Call(renderers->items[i],"get_enabled")))++enabledCount;
    bool lookup=Read<bool>(view,"inLookupMode","System.Boolean"),cameraLookup=Read<bool>(nativeCamera,"isLookup","System.Boolean");
    auto gamepad=Read<void*>(refs,"gamepadPlayerMovement","Virtuallyz.Syberia.InOut.Flat.GamepadPlayerMovement");auto mouse=Read<void*>(refs,"mousePlayerMovement","Virtuallyz.Syberia.InOut.MouseAgentPlayerMovement");
    bool gamepadEnabled=Alive(gamepad)&&il::Value<bool>(il::Call(gamepad,"get_enabled")),canInput=Read<bool>(gamepad,"canInput","System.Boolean"),mouseEnabled=Alive(mouse)&&il::Value<bool>(il::Call(mouse,"get_enabled"));
    bool controller=true;void* movementArgs[]={&controller};bool prevented=il::Value<bool>(il::Invoke(il::Exact("Virtuallyz.Syberia.Core.InOut","View","MovementIsPrevented",{"System.Boolean"}),nullptr,movementArgs));
    auto motor=Read<void*>(player,"<Mover>k__BackingField","Virtuallyz.Syberia.Core.Characters.Move.ICharacterMover");
    auto manager=Read<void*>(motor,"MovementManager","Virtuallyz.Syberia.CharactersComponents.Movement.ICharacterPathInternalMover");auto agent=Read<void*>(manager,"agent","UnityEngine.AI.NavMeshAgent");bool agentEnabled=Alive(agent)&&il::Value<bool>(il::Call(agent,"get_enabled"));
    Log("First-person controls gamepadEnabled=%d canInput=%d mouseEnabled=%d movementPrevented=%d navAgentEnabled=%d",gamepadEnabled,canInput,mouseEnabled,prevented,agentEnabled);
    Log("First-person requested=%d active=%d reason=%s nativeFirstCamera=%d nativeAsked=%d inspection=%d cameraLookup=%d headDistance=%.3f camera=(%.3f %.3f %.3f) head=(%.3f %.3f %.3f) bodyRenderersEnabled=%u/%llu",wanted,active,reason,cameraActive,NativeAsking(),lookup,cameraLookup,distance,cameraPosition.x,cameraPosition.y,cameraPosition.z,headPosition.x,headPosition.y,headPosition.z,enabledCount,renderers?renderers->length:0);
}
}
void Initialize(){
    if(!fpcontrols::Initialize())Log("Stable first-person controls unavailable; previous camera/input behavior retained");
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";wanted=GetPrivateProfileIntW(L"FirstPerson",L"Enabled",0,ini.c_str())!=0;hideBody=GetPrivateProfileIntW(L"FirstPerson",L"HideBody",1,ini.c_str())!=0;
    auto flat=il::Class("Virtuallyz.Syberia.InOut.Flat","FlatView"),view=il::Class("Virtuallyz.Syberia.Core.InOut","View");
    auto get=[&](void* cls,const char* name,const char* type){auto field=cls?il::class_get_field_from_name(cls,name):nullptr;return field&&(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))==type?field:nullptr;};
    lastViewField=get(flat,"<LastInstance>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatView");
    firstField=get(view,"FirstPersonAskers","Virtuallyz.FeatureAskersList<System.Object>");lockedField=get(view,"LockedCameraAskers","Virtuallyz.FeatureAskersList<System.Object>");
    available=lastViewField&&firstField&&lockedField;
    nativecamera::Initialize();
    scriptedcamera::Initialize();
    if(hideBody)available=available&&il::Exact(flat,"HidePlayerModel")&&il::Exact("UnityEngine","GameObject","get_layer")&&il::Exact("UnityEngine","GameObject","set_layer",{"System.Int32"});
    if(available)InitializeInspectionHandoff();
    Log("First-person native API available=%d requested=%d hideBody=%d (F5 toggles); camera-only activation; body hidden only within HDRP rendering; no global mode/visibility request",available,wanted,hideBody);
}
void Toggle(const char* source){wanted=!wanted;reportAt=0;Log("%s first-person requested=%d available=%d",source,wanted,available);}
void Update(bool stereoActive){
    if(!available)return;
    // This runs on the Unity render-loop/main thread. Optional camera errors must
    // not invalidate a correctly rendered stereo pair.
    bool previousFailure=il::failed;il::failed=false;
    bool ok=true;
    auto view=Static(lastViewField);auto player=Read<void*>(view,"player","Virtuallyz.Syberia.Core.Characters.Player");
    bool live=Alive(view)&&Alive(player);auto level=Read<void*>(view,"<level>k__BackingField","Virtuallyz.Syberia.Core._World.Level");auto mainMenu=Read<void*>(view,"<mainMenu>k__BackingField","Virtuallyz.Syberia.Core._MainMenu.MainMenu");
    bool video=Read<bool>(view,"<inVideoMode>k__BackingField","System.Boolean"),talk=Read<bool>(view,"<InTalkMode>k__BackingField","System.Boolean"),locked=BeingAsked(Static(lockedField));
    auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto nativeCamera=Read<void*>(refs,"firstPlayerCameraPosition","Virtuallyz.Syberia.InOut.Flat.Cameras.PlayerCameraPosition");
    bool other=NativeAsking();
    bool scripted=live&&scriptedcamera::Active(player);
    bool scene=stereoActive&&live&&level&&!mainMenu&&!video&&!talk&&!locked&&!other;
    bool active=ok&&wanted&&scene&&!scripted;
    const bool lookup=il::Value<bool>(il::Invoke(il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","get_InLookupMode")));
    const auto interaction=lookup&&live?ReadInspectionInteraction(level,scene&&!scripted):InspectionInteraction{};
    nativecamera::FinishInspection(view,level,lookup&&live,interaction.element,interaction.canClose);
    // Keep yielding for this frame even if the recovery just selected a wide shot.
    const bool inspection=lookup||(live&&InspectionZoneActive());
    bool gameplay=scene&&!scripted&&!inspection;
    nativecamera::Remember(view,level,nativeCamera,gameplay,inspection);
    if(active)ok=SetCamera(view,nativeCamera,true,inspection);
    else ok=ReleaseCamera();
    if(!ok){wanted=false;ReleaseCamera();Log("First-person camera activation failed; returning to native camera");}
    // Native Current/IsActive can change during ordinary gameplay without F5 or
    // a scripted-mode request. Preserve controls, calibration and render-only
    // body hiding for the owned session instead of dropping back to native input.
    activeNow=active&&ok&&!inspection;
    fpcontrols::SetContext(view,player,nativeCamera,active&&ok);
    fpcontrols::SuspendForInspection(inspection);
    fpcontrols::Stabilize();
    // A scripted action may need the last genuine scene camera before it selects
    // its own shot. Existing native selections still take priority in Restore.
    nativecamera::Restore(view,level,nativeCamera,!wanted||scripted,ok&&scene,inspection);
    Report(view,player,active&&ok,!wanted?"third-person":!stereoActive?"stereo/menu off":!live||!level?"no live player":mainMenu?"main menu":video?"video":talk?"conversation":locked?"locked camera":other?"native first-person request":scripted?"scripted action":inspection?"object inspection":"gameplay");
    il::failed=previousFailure;
}
bool BeginBodyRender(){
    if(!activeNow||!hideBody||!bodyLayers.empty())return false;
    auto view=controlledViewRoot?il::gchandle_get_target(controlledViewRoot):nullptr;
    auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto renderers=Read<il::Array*>(refs,"bodyRenderers","UnityEngine.Renderer[]");
    if(!Alive(view)||!renderers||renderers->length>128)return false;
    bool previousFailure=il::failed;il::failed=false;bool ok=true;
    for(uintptr_t i=0;i<renderers->length&&ok;++i){
        auto renderer=renderers->items[i];if(!Alive(renderer))continue;
        auto go=il::Call(renderer,"get_gameObject");if(!Alive(go)){ok=false;break;}
        bool duplicate=false;for(auto& saved:bodyLayers)if(il::gchandle_get_target(saved.root)==go)duplicate=true;if(duplicate)continue;
        bool read{};auto layer=il::Call(go,"get_layer",{},nullptr,&read);int value=il::Value<int>(layer);
        if(!read||value<0||value>31){ok=false;break;}
        auto root=il::gchandle_new(go,false);if(!root){ok=false;break;}bodyLayers.push_back({root,value,value});
    }
    if(ok&&!bodyLayers.empty())il::Call(view,"HidePlayerModel",{},nullptr,&ok);
    unsigned changed{};for(auto& saved:bodyLayers){auto go=il::gchandle_get_target(saved.root);saved.hidden=il::Value<int>(il::Call(go,"get_layer"));if(saved.hidden!=saved.saved)++changed;}
    if(!ok||il::failed){Log("Render-only body hide failed; restoring captured layers");EndBodyRender();il::failed=previousFailure;return false;}
    if(GetTickCount64()>=bodyReportAt)Log("Render-only body hide objects=%zu changed=%u; native visibility request untouched",bodyLayers.size(),changed);
    il::failed=previousFailure;return !bodyLayers.empty();
}
void EndBodyRender(){
    if(bodyLayers.empty())return;bool previousFailure=il::failed;il::failed=false;unsigned restored{};
    for(auto& saved:bodyLayers){auto go=il::gchandle_get_target(saved.root);if(Alive(go)){
        void* args[]={&saved.saved};bool ok{};il::Call(go,"set_layer",{"System.Int32"},args,&ok);if(ok)++restored;
    }if(saved.root)il::gchandle_free(saved.root);}
    if(GetTickCount64()>=bodyReportAt){Log("Render-only body layers restored=%u/%zu before gameplay resumes",restored,bodyLayers.size());bodyReportAt=GetTickCount64()+5000;}
    bodyLayers.clear();il::failed=previousFailure;
}

}
