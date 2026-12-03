#include "NativeCameraReturn.h"
#include "NativeCameraReturnPolicy.h"
#include "Il2Cpp.h"
#include <MinHook.h>
#include <atomic>
#include <cmath>

namespace nativecamera { namespace {
void* lastViewField{};void* getCurrent{};void* getFrame{};
void(*originalSetCurrent)(void*,void*);
uint32_t viewRoot{},levelRoot{},savedRoot{},pendingRoot{};
uint64_t pendingFrame{};bool available{};thread_local bool restoring{};
ReturnGate gate;
CompletedInspectionGate inspectionGate;
std::atomic<uint64_t> generation{};
std::atomic<uint64_t> levelGeneration{};
constexpr auto cameraType="Virtuallyz.Syberia.InOut.Flat.Cameras.CameraPosition";
constexpr auto zoneType="Virtuallyz.Syberia.InOut.Flat.Cameras.CameraZone";
struct InspectionBindings {
    void* activableClass{};
    void* usedCamera{};
    void* lastUsedCamera{};
    void* activating{};
    void* deactivating{};
    void* wantsActivation{};
    void* conditionPassed{};
    void* closeDelay{};
    void* currentZone{};
    void* closeZone{};
    void* brainBlending{};
    void* gameTime{};
    bool ready{};
} inspection;
void* Target(uint32_t root){return root?il::gchandle_get_target(root):nullptr;}
void Free(uint32_t& root){if(root)il::gchandle_free(root);root=0;}
void* Field(void* object,const char* name,const char* type){
    if(!object)return nullptr;
    for(auto cls=((il::Object*)object)->klass;cls;cls=il::class_get_parent(cls))
        if(auto field=il::class_get_field_from_name(cls,name))
            if(!(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))==type)return field;
    return nullptr;
}
template<class T>T Read(void* object,const char* name,const char* type){T result{};if(auto field=Field(object,name,type))il::field_get_value(object,field,&result);return result;}
template<class T>T ReadBound(void* object,void* field){
    T result{};
    il::field_get_value(object,field,&result);
    return result;
}
bool Alive(void* object){
    if(!object)return false;void* args[]={object};bool ok{};
    auto result=il::Invoke(il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"}),nullptr,args,&ok);
    return ok&&il::Value<bool>(result);
}
void* VCam(void* camera){return Read<void*>(camera,"vCam","Cinemachine.CinemachineVirtualCameraBase");}
std::string Name(void* object){return Alive(object)?il::Text(il::Call(object,"get_name")):std::string{};}
uint64_t Frame(){return (uint64_t)(uint32_t)il::Value<int>(il::Invoke(getFrame));}
bool Candidate(void* camera,void* first){
    bool alive=Alive(camera);auto vcam=alive?VCam(camera):nullptr;
    auto go=Alive(vcam)?il::Call(vcam,"get_gameObject"):nullptr;
    return CanRemember(alive,camera==first,Read<bool>(camera,"isLookup","System.Boolean"),
        Alive(go)&&il::Value<bool>(il::Call(go,"get_activeInHierarchy"))&&il::Value<bool>(il::Call(vcam,"get_enabled")));
}
bool InstanceOf(void* object,void* expected){
    if(!object)return false;
    for(auto cls=((il::Object*)object)->klass;cls;cls=il::class_get_parent(cls))
        if(cls==expected)return true;
    return false;
}
void InitializeInspectionReturn(){
    constexpr auto cameraNamespace="Virtuallyz.Syberia.InOut.Flat.Cameras";
    auto zone=il::Class(cameraNamespace,"CameraZone");
    auto activable=il::Class(cameraNamespace,"ActivableCameraZone");
    auto brain=il::Class("Cinemachine","CinemachineBrain");
    auto field=[](void* cls,const char* name,const char* type){
        auto member=cls?il::class_get_field_from_name(cls,name):nullptr;
        return member&&!(il::field_get_flags(member)&0x10)&&il::Type(il::field_get_type(member))==type?member:nullptr;
    };
    auto method=[](void* descriptor,const char* result,bool isStatic){
        return il::Pointer(descriptor)&&il::Type(il::method_get_return_type(descriptor))==result&&
            bool(il::method_get_flags(descriptor,nullptr)&0x10)==isStatic?descriptor:nullptr;
    };
    inspection.activableClass=activable;
    inspection.usedCamera=field(zone,"<usedCam>k__BackingField",cameraType);
    inspection.lastUsedCamera=field(zone,"lastUsedCam",cameraType);
    inspection.activating=field(zone,"checkZoneActivate","UnityEngine.Coroutine");
    inspection.deactivating=field(zone,"checkZoneDeactivate","UnityEngine.Coroutine");
    inspection.wantsActivation=field(activable,"shouldBeActivated","System.Boolean");
    inspection.conditionPassed=field(activable,"wasPassingCondition","System.Boolean");
    inspection.closeDelay=field(activable,"delayToDeactivate","System.Single");
    inspection.currentZone=method(il::Exact(zone,"get_Current"),zoneType,true);
    inspection.closeZone=method(il::Exact(activable,"DeactivateCamera"),"System.Void",false);
    inspection.brainBlending=method(il::Exact(brain,"get_IsBlending"),"System.Boolean",false);
    inspection.gameTime=method(il::Exact("UnityEngine","Time","get_time"),"System.Single",true);
    inspection.ready=zone&&activable&&inspection.usedCamera&&inspection.lastUsedCamera&&
        inspection.activating&&inspection.deactivating&&inspection.wantsActivation&&
        inspection.conditionPassed&&inspection.closeDelay&&inspection.currentZone&&
        inspection.closeZone&&inspection.brainBlending&&inspection.gameTime;
    Log("Shared native inspection exit available=%d",inspection.ready);
}
void Sync(void* view,void* level){
    if(view==Target(viewRoot)&&level==Target(levelRoot))return;
    const auto next = generation.fetch_add(1, std::memory_order_relaxed) + 1;
    Free(savedRoot);Free(pendingRoot);Free(viewRoot);Free(levelRoot);gate.Reset();inspectionGate.Reset();
    if(view&&level){viewRoot=il::gchandle_new(view,false);levelRoot=il::gchandle_new(level,false);}
    levelGeneration.store(viewRoot && levelRoot ? next : 0, std::memory_order_relaxed);
}
void Save(void* camera,const char* source){
    if(camera==Target(savedRoot))return;
    auto root=il::gchandle_new(camera,false);if(!root)return;
    Free(savedRoot);savedRoot=root;
    generation.fetch_add(1,std::memory_order_relaxed);
    Log("Native camera return recorded name=%s source=%s; original camera object retained",Name(camera).c_str(),source);
}
struct ActivationResult {bool success{},selected{};};
ActivationResult ActivateSaved(void* saved){
    bool preventInput=false,ok{};
    void* args[]={&preventInput};
    const bool wasRestoring=restoring;
    restoring=true;
    il::Call(saved,"ActivateCamera",{"System.Boolean"},args,&ok);
    restoring=wasRestoring;
    const bool selected=il::Invoke(getCurrent)==saved;
    return {ok&&selected,selected};
}
void SetCurrent(void* camera,void* info){
    originalSetCurrent(camera,info);if(!available||restoring||!camera)return;
    bool previous=il::failed;il::failed=false;
    void* view{};if(lastViewField)il::field_static_get_value(lastViewField,&view);
    auto level=Read<void*>(view,"<level>k__BackingField","Virtuallyz.Syberia.Core._World.Level");
    auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto first=Read<void*>(refs,"firstPlayerCameraPosition","Virtuallyz.Syberia.InOut.Flat.Cameras.PlayerCameraPosition");
    Sync(view,level);
    if(viewRoot&&levelRoot&&Candidate(camera,first)){
        auto root=il::gchandle_new(camera,false);if(root){Free(pendingRoot);pendingRoot=root;pendingFrame=Frame();}
    }
    il::failed=previous;
}
}
void Initialize(){
    auto flat=il::Class("Virtuallyz.Syberia.InOut.Flat","FlatView");
    lastViewField=flat?il::class_get_field_from_name(flat,"<LastInstance>k__BackingField"):nullptr;
    getCurrent=il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","get_Current");
    getFrame=il::Exact("UnityEngine","Time","get_frameCount");
    auto setter=il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","set_Current",{"Virtuallyz.Syberia.InOut.Flat.Cameras.CameraPosition"});
    auto target=il::Pointer(setter);
    if(!lastViewField||!(il::field_get_flags(lastViewField)&0x10)||!getCurrent||!getFrame||!target||!(il::method_get_flags(setter,nullptr)&0x10)||
       !il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","ActivateCamera",{"System.Boolean"})){
        Log("Native camera return observer unavailable; original rendering path retained");return;
    }
    auto created=MH_CreateHook(target,&SetCurrent,(void**)&originalSetCurrent);
    auto enabled=created==MH_OK?MH_EnableHook(target):created;available=enabled==MH_OK;
    Log("Native camera return observer=%d/%d; records game selections, no third-person pose/input override",created,enabled);
    if(available)InitializeInspectionReturn();
}
void Remember(void* view,void* level,void* first,bool gameplay,bool inspection){
    if(!available)return;Sync(view,level);
    if(!viewRoot||!levelRoot){Free(pendingRoot);return;}
    if(gameplay&&!inspection){
        auto frame=Frame();auto pending=Target(pendingRoot);
        if(frame>=pendingFrame&&frame-pendingFrame<=1&&Candidate(pending,first))Save(pending,"native selector");
        auto current=il::Invoke(getCurrent);
        if(Candidate(current,first))Save(current,"native current before first-person activation");
    }
    Free(pendingRoot);
}
void RestoreBeforeInspection(void* view,void* level,void* first){
    if(!available)return;
    Sync(view,level);
    auto current=il::Invoke(getCurrent);
    const bool hasNativeSelection=current!=first&&Alive(current);
    if(hasNativeSelection)return;
    auto saved=Target(savedRoot);
    auto firstVCam=VCam(first);
    bool released=Alive(firstVCam)&&!il::Value<bool>(il::Call(first,"IsActive"))&&
        il::Value<int>(il::Call(firstVCam,"get_Priority"))==0;
    if(!CanRestoreBeforeInspection(hasNativeSelection,released,Candidate(saved,first)))return;
    const auto result=ActivateSaved(saved);
    Log("Native inspection return camera name=%s selected=%d before zone activation",Name(saved).c_str(),result.success);
}
void FinishInspection(void* view,void* level,bool lookup,void* activeInteraction,bool canClose){
    if(!available||!inspection.ready||restoring)return;
    if(!lookup||!level){
        inspectionGate.Reset();
        return;
    }
    Sync(view,level);
    auto zone=il::Invoke(inspection.currentZone);
    auto current=il::Invoke(getCurrent);
    if(!viewRoot||!levelRoot||!InstanceOf(zone,inspection.activableClass)||!Alive(zone)||
       !Alive(current)||!Read<bool>(current,"isLookup","System.Boolean")){
        inspectionGate.Reset();
        return;
    }

    auto usedCamera=ReadBound<void*>(zone,inspection.usedCamera);
    auto lastUsedCamera=ReadBound<void*>(zone,inspection.lastUsedCamera);
    if(!OwnsInspectionCamera(current,usedCamera,lastUsedCamera)){
        inspectionGate.Reset();
        return;
    }

    CompletedInspectionState state{};
    state.zoneInactive=!ReadBound<bool>(zone,inspection.wantsActivation);
    state.conditionFailed=!ReadBound<bool>(zone,inspection.conditionPassed);
    state.interactionOwnsZone=activeInteraction==zone;
    state.closeAllowed=canClose&&!activeInteraction;
    state.zoneTransitionPending=ReadBound<void*>(zone,inspection.activating)||
        ReadBound<void*>(zone,inspection.deactivating);
    double time{};
    if(state.closeAllowed&&state.zoneInactive&&!state.zoneTransitionPending){
        auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
        auto brain=Read<void*>(refs,"cinemachineBrain","Cinemachine.CinemachineBrain");
        bool readBlend{},readTime{};
        auto blend=Alive(brain)?il::Invoke(inspection.brainBlending,brain,nullptr,&readBlend):nullptr;
        state.brainBlending=!readBlend||il::Value<bool>(blend);
        state.nativeCloseDelay=ReadBound<float>(zone,inspection.closeDelay);
        time=il::Value<float>(il::Invoke(inspection.gameTime,nullptr,nullptr,&readTime));
        state.closeAllowed=readTime&&std::isfinite(time)&&std::isfinite(state.nativeCloseDelay)&&state.nativeCloseDelay>=0;
    }
    if(!inspectionGate.Observe(Frame(),time,reinterpret_cast<uintptr_t>(zone),
           reinterpret_cast<uintptr_t>(current),state))return;

    // Automatic condition-based deactivation can stop at the camera stack
    // check even after the interaction module releases the zone. Run the native
    // exit after its delay so it can apply its authored camera, zone and blend.
    bool invoked{};
    il::Invoke(inspection.closeZone,zone,nullptr,&invoked);
    auto selected=il::Invoke(getCurrent);
    Log("Shared native inspection exit zone=%s attached=%d invoked=%d changed=%d next=%s",
        Name(zone).c_str(),usedCamera==current,invoked,selected!=current,Name(selected).c_str());
}
void Restore(void* view,void* level,void* first,bool originalRequested,bool gameplay,bool inspection){
    if(!available)return;Sync(view,level);auto saved=Target(savedRoot);
    auto current=il::Invoke(getCurrent);
    auto refs=Read<void*>(view,"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");
    auto brain=Read<void*>(refs,"cinemachineBrain","Cinemachine.CinemachineBrain");auto firstVCam=VCam(first);
    auto active=Alive(brain)?il::Call(brain,"get_ActiveVirtualCamera"):nullptr;
    bool firstSelected=Alive(first)&&il::Value<bool>(il::Call(first,"IsActive"));
    int firstPriority=Alive(firstVCam)?il::Value<int>(il::Call(firstVCam,"get_Priority")):-1;
    ReturnState state{originalRequested,gameplay,inspection,Alive(current),firstVCam&&active==firstVCam,
        !firstSelected&&firstPriority==0,Candidate(saved,first)};
    if(!gate.Observe(Frame(),state))return;
    const auto result=ActivateSaved(saved);
    Log("Native original camera return name=%s success=%d selected=%d; no pose, distance, priority or controller writes by mod",Name(saved).c_str(),result.success,result.selected);
}
uint64_t Generation(){return generation.load(std::memory_order_relaxed);}
uint64_t LevelGeneration(){return levelGeneration.load(std::memory_order_relaxed);}
}
