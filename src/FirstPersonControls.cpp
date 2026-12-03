#include "FirstPersonControls.h"
#include "FirstPersonMotion.h"
#include "ScriptedCameraContext.h"
#include "Il2Cpp.h"
#include <MinHook.h>
#include <algorithm>

namespace fpcontrols {namespace {
struct V2 {float x{},y{};};static_assert(sizeof(V2)==8);
uint32_t viewRoot{},playerRoot{},cameraRoot{},helperRoot{},rightRoot{},leftRoot{};
bool installed{},ready{},consumeRight{},inspectionSuspended{};thread_local bool rawRead{};float yaw{},turnRate=90,deadzone=.2f;Vec3 offset{};
uint64_t lastTurnFrame=UINT64_MAX,reportAt{};unsigned earlyUpdates{},cameraWrites{},movementCalls{},rightConsumed{};V2 lastRight{},lastLeft{};
void* getFrame{};void* getDelta{};void* getCurrentPad{};void* getCurrentCamera{};void* getLookup{};void* resetView{};
void(*originalUpdate)(void*,void*);void(*originalPush)(void*,void*,void*);void(*originalMove)(void*,float,void*);V2(*originalRead)(void*,void*);
void* Target(uint32_t root){return root?il::gchandle_get_target(root):nullptr;}
void Free(uint32_t& root){if(root)il::gchandle_free(root);root=0;}
void* Field(void* object,const char* name,const char* type){if(!object)return nullptr;for(auto c=((il::Object*)object)->klass;c;c=il::class_get_parent(c))if(auto f=il::class_get_field_from_name(c,name))return !(il::field_get_flags(f)&0x10)&&il::Type(il::field_get_type(f))==type?f:nullptr;return nullptr;}
template<class T>T Read(void* object,const char* name,const char* type){T result{};if(auto f=Field(object,name,type))il::field_get_value(object,f,&result);return result;}
void* Get(void* object,const char* name){return object?il::Call(object,name):nullptr;}
bool Alive(void* object){static auto method=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});void* args[]={object};return object&&il::Value<bool>(il::Invoke(method,nullptr,args));}
void* Refs(){return Read<void*>(Target(viewRoot),"<flatViewRefs>k__BackingField","Virtuallyz.Syberia.InOut.Flat.FlatViewRefs");}
bool Flag(void* object,const char* name){return Read<bool>(object,name,"System.Boolean");}
bool GlobalAsked(const char* name){auto cls=il::Class("Virtuallyz.Syberia.Core.InOut","View");auto field=cls?il::class_get_field_from_name(cls,name):nullptr;void* list{};if(field)il::field_static_get_value(field,&list);return list&&il::Value<bool>(Get(list,"get_IsBeingAsked"));}
bool Allowed(){
    if(inspectionSuspended)return false;
    auto view=Target(viewRoot),player=Target(playerRoot),camera=Target(cameraRoot);
    if(!installed||!Alive(view)||!Alive(player)||!Alive(camera))return false;
    if(Flag(view,"<inVideoMode>k__BackingField")||Flag(view,"<InTalkMode>k__BackingField")||Read<void*>(view,"<mainMenu>k__BackingField","Virtuallyz.Syberia.Core._MainMenu.MainMenu"))return false;
    if(GlobalAsked("LockedCameraAskers")||GlobalAsked("FirstPersonAskers"))return false;
    if(scriptedcamera::Active(player))return false;
    // Object close-ups (for example the fax) use the current camera's lookup
    // flag rather than a global first-person request. Pause overrides there,
    // retaining the calibrated session so it resumes when inspection ends.
    if(il::Value<bool>(il::Invoke(getLookup)))return false;
    // The game's ordinary camera selector can change Current while the mod is
    // still in first-person gameplay. That is not a request to end this session.
    // SetContext owns its lifetime; the native scripted-mode guards above yield.
    return true;
}
bool SetPose(void* transform,Vec3 position,Quat rotation){
    void* p[]={&position};void* q[]={&rotation};bool a{},b{};il::Call(transform,"set_position",{"UnityEngine.Vector3"},p,&a);il::Call(transform,"set_rotation",{"UnityEngine.Quaternion"},q,&b);return a&&b;
}
bool MakeHelper(){
    if(Alive(Target(helperRoot)))return true;Free(helperRoot);
    auto cls=il::Class("UnityEngine","GameObject");auto go=cls?il::object_new(cls):nullptr;if(!go)return false;
    auto root=il::gchandle_new(go,false);void* args[]={il::string_new("SyberiaVR_MovementHeading")};bool ok{};il::Invoke(il::Exact(cls,".ctor",{"System.String"}),go,args,&ok);
    int hide=61;void* hideArgs[]={&hide};il::Call(go,"set_hideFlags",{"UnityEngine.HideFlags"},hideArgs);void* keep[]={go};il::Invoke(il::Exact("UnityEngine","Object","DontDestroyOnLoad",{"UnityEngine.Object"}),nullptr,keep);
    auto transform=Get(go,"get_transform");if(ok&&transform)helperRoot=il::gchandle_new(transform,false);il::gchandle_free(root);return helperRoot!=0;
}
void Apply(bool allowCalibration){
    if(!Allowed())return;auto refs=Refs(),main=Read<void*>(refs,"mainCamera","UnityEngine.Camera");if(!Alive(main))return;
    auto mainTransform=Get(main,"get_transform"),rootTransform=Get(Target(playerRoot),"get_transform");auto rootPosition=il::Value<Vec3>(Get(rootTransform,"get_position"));
    if(!ready){
        // Use the native first-person pose only for initial calibration. Once
        // calibrated, keep the anchor/yaw through ordinary native camera changes.
        if(il::Invoke(getCurrentCamera)!=Target(cameraRoot)||!il::Value<bool>(il::Call(Target(cameraRoot),"IsActive")))return;
        if(!allowCalibration)return;auto head=Read<void*>(Target(playerRoot),"headTr","UnityEngine.Transform");if(!Alive(head))return;
        auto headPosition=il::Value<Vec3>(Get(head,"get_position")),nativePosition=il::Value<Vec3>(Get(mainTransform,"get_position"));auto delta=nativePosition-headPosition;
        if(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z>.36f)return;
        auto nativeRotation=il::Value<Quat>(Get(mainTransform,"get_rotation"));yaw=fpmotion::YawAngle(nativeRotation);offset=Rotate(Inv(fpmotion::Heading(yaw)),nativePosition-rootPosition);
        if(!std::isfinite(offset.x)||!std::isfinite(offset.y)||!std::isfinite(offset.z)||offset.y<.4f||offset.y>2.5f||std::abs(offset.x)>.75f||std::abs(offset.z)>.75f)return;
        if(!MakeHelper())return;ready=true;lastTurnFrame=UINT64_MAX;Log("Stable first-person calibrated yaw=%.3f offset=(%.3f %.3f %.3f); root position replaces animated head motion",yaw,offset.x,offset.y,offset.z);
    }
    auto position=fpmotion::CameraPosition(rootPosition,offset,yaw);auto rotation=fpmotion::Heading(yaw);
    if(SetPose(mainTransform,position,rotation)){((void(*)(void*))resetView)(main);++cameraWrites;}
    SetPose(Target(helperRoot),position,rotation);
    if(GetTickCount64()>=reportAt){auto current=il::Invoke(getCurrentCamera);auto name=il::Text(Get(current,"get_name"));Log("Stable first-person ready=%d yaw=%.4f right=(%.3f %.3f) left=(%.3f %.3f) earlyUpdates=%u cameraWrites=%u movementOverrides=%u rightConsumed=%u offset=(%.3f %.3f %.3f) nativeCurrent=%s nativeFirstCamera=%d",ready,yaw,lastRight.x,lastRight.y,lastLeft.x,lastLeft.y,earlyUpdates,cameraWrites,movementCalls,rightConsumed,offset.x,offset.y,offset.z,name.c_str(),il::Value<bool>(il::Call(Target(cameraRoot),"IsActive")));reportAt=GetTickCount64()+5000;earlyUpdates=cameraWrites=movementCalls=rightConsumed=0;}
}
void TurnInput(){
    if(!ready||!Allowed())return;auto frame=(uint64_t)(uint32_t)il::Value<int>(il::Invoke(getFrame));if(frame==lastTurnFrame)return;lastTurnFrame=frame;lastRight={};consumeRight=false;
    DWORD focus{};GetWindowThreadProcessId(GetForegroundWindow(),&focus);auto view=Target(viewRoot);
    if(focus!=GetCurrentProcessId()||!il::Value<bool>(Get(view,"get_IsUsingController")))return;
    bool controller=true;void* args[]={&controller};if(il::Value<bool>(il::Invoke(il::Exact("Virtuallyz.Syberia.Core.InOut","View","MovementIsPrevented",{"System.Boolean"}),nullptr,args)))return;
    auto gamepad=Get(view,"get_DetectedGamepad");if(!gamepad)gamepad=Get(view,"GetCurrentGamepad");if(!gamepad)gamepad=il::Invoke(getCurrentPad);
    auto left=Get(gamepad,"get_leftStick");if(Target(leftRoot)!=left){Free(leftRoot);if(left)leftRoot=il::gchandle_new(left,false);}
    auto right=Get(gamepad,"get_rightStick");if(!right){Free(rightRoot);return;}if(Target(rightRoot)!=right){Free(rightRoot);rightRoot=il::gchandle_new(right,false);}
    rawRead=true;lastRight=il::Value<V2>(Get(right,"ReadValue"));rawRead=false;consumeRight=true;
    float dt=il::Value<float>(il::Invoke(getDelta));yaw=fpmotion::Turn(yaw,lastRight.x,dt,turnRate,deadzone);
}
void Update(void* self,void* info){
    bool previous=il::failed;if(self==Target(viewRoot)&&Allowed()){TurnInput();Apply(false);++earlyUpdates;}il::failed=previous;originalUpdate(self,info);
}
void Push(void* self,void* state,void* info){originalPush(self,state,info);bool previous=il::failed;if(self==Read<void*>(Refs(),"cinemachineBrain","Cinemachine.CinemachineBrain"))Apply(true);il::failed=previous;}
void Move(void* self,float dt,void* info){
    bool previous=il::failed;auto gamepad=Read<void*>(Refs(),"gamepadPlayerMovement","Virtuallyz.Syberia.InOut.Flat.GamepadPlayerMovement");
    if(self!=gamepad||!ready||!Allowed()){il::failed=previous;originalMove(self,dt,info);return;}
    auto reference=Field(self,"<cameraTr>k__BackingField","UnityEngine.Transform"),rotation=Field(self,"cameraRotationUponInputPush","UnityEngine.Quaternion");
    if(!reference||!rotation||!Alive(Target(helperRoot))){il::failed=previous;originalMove(self,dt,info);return;}
    auto savedReference=Read<void*>(self,"<cameraTr>k__BackingField","UnityEngine.Transform");auto savedRotation=Read<Quat>(self,"cameraRotationUponInputPush","UnityEngine.Quaternion");auto heading=fpmotion::Heading(yaw);
    il::field_set_value_object(self,reference,Target(helperRoot));il::field_set_value(self,rotation,&heading);
    originalMove(self,dt,info);
    il::field_set_value_object(self,reference,savedReference);il::field_set_value(self,rotation,&savedRotation);++movementCalls;
    il::failed=previous;
}
V2 StickRead(void* self,void* info){
    auto result=originalRead(self,info);if(self==Target(rightRoot)&&!rawRead&&consumeRight&&ready&&Allowed()){++rightConsumed;return {};}
    if(self==Target(leftRoot)&&ready)lastLeft=result;return result;
}
}
bool Initialize(){
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";turnRate=(float)GetPrivateProfileIntW(L"FirstPerson",L"SmoothTurnDegreesPerSecond",90,ini.c_str());turnRate=std::clamp(turnRate,1.f,360.f);
    getFrame=il::Exact("UnityEngine","Time","get_frameCount");getDelta=il::Exact("UnityEngine","Time","get_deltaTime");getCurrentPad=il::Exact("UnityEngine.InputSystem","Gamepad","get_current");getCurrentCamera=il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","get_Current");getLookup=il::Exact("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition","get_InLookupMode");resetView=il::resolve_icall("UnityEngine.Camera::ResetWorldToCameraMatrix");
    void* pointers[]={il::Pointer(il::Exact("Virtuallyz.Syberia.InOut.Flat","FlatView","Update")),il::Pointer(il::Exact("Cinemachine","CinemachineBrain","PushStateToUnityCamera",{"Cinemachine.CameraState&"})),il::Pointer(il::Exact("Virtuallyz.Syberia.InOut","BaseAxisPlayerMovement","OnUpdate",{"System.Single"})),il::Pointer(il::Exact("UnityEngine.InputSystem.Controls","StickControl","ReadValue"))};
    uint32_t align{};if(!getFrame||!getDelta||!getCurrentPad||!getCurrentCamera||!getLookup||!resetView||il::class_value_size(il::Class("UnityEngine","Vector2"),&align)!=sizeof(V2))return false;
    void* hooks[]={(void*)&Update,(void*)&Push,(void*)&Move,(void*)&StickRead};void** originals[]={(void**)&originalUpdate,(void**)&originalPush,(void**)&originalMove,(void**)&originalRead};
    for(int i=0;i<4;++i){auto result=pointers[i]?MH_CreateHook(pointers[i],hooks[i],originals[i]):MH_ERROR_NOT_EXECUTABLE;if(result!=MH_OK){Log("Stable first-person hook creation index=%d error=%d",i,result);return false;}}
    for(int i=0;i<4;++i)if(MH_EnableHook(pointers[i])!=MH_OK)return false;
    installed=true;Log("Stable first-person hooks installed smoothTurn=%.1f deg/s deadzone=%.2f; left translates, right turns, animation sway excluded",turnRate,deadzone);return true;
}
void SetContext(void* view,void* player,void* camera,bool active){
    if(!installed)return;if(active&&view==Target(viewRoot)&&player==Target(playerRoot)&&camera==Target(cameraRoot))return;
    Free(viewRoot);Free(playerRoot);Free(cameraRoot);Free(rightRoot);Free(leftRoot);consumeRight=false;ready=false;lastTurnFrame=UINT64_MAX;lastRight=lastLeft={};
    if(active){viewRoot=il::gchandle_new(view,false);playerRoot=il::gchandle_new(player,false);cameraRoot=il::gchandle_new(camera,false);}
}
void SuspendForInspection(bool suspended){
    inspectionSuspended=suspended;
    if(suspended)consumeRight=false;
}
void Stabilize(){bool previous=il::failed;Apply(true);il::failed=previous;}
bool IsGameplayActive(){bool previous=il::failed;bool active=ready&&Allowed();il::failed=previous;return active;}
}
