#include "GamepadShortcuts.h"
#include "Il2Cpp.h"
#include <MinHook.h>

namespace gamepadkeys {namespace {
void* currentPad{};void* pressed{};void* alive{};void* lastViewField{};void* lastPad{};
bool installed{};int leftKey=-1,rightKey=-1,idle=-1;uint64_t lastFrame=UINT64_MAX;
StickClickEdges edges;
void(*trigger)(void*,void*,int,int,void*);
bool Enum(const char* type,const char* name,int& value){auto c=il::Class("Virtuallyz.Syberia.Core.InOut",type);auto f=c?il::class_get_field_from_name(c,name):nullptr;uint32_t align{};if(!f||il::class_value_size(c,&align)!=sizeof(int)||(il::field_get_flags(f)&0x50)!=0x50)return false;il::field_static_get_value(f,&value);return true;}
void Trigger(void* self,void* control,int key,int state,void* info){
    // Keep the native input-state cache neutral for the two reassigned buttons.
    // Raw InputSystem values remain intact for polling and controller detection.
    trigger(self,control,key,installed&&(key==leftKey||key==rightKey)?idle:state,info);
}
}
bool Initialize(){
    currentPad=il::Exact("UnityEngine.InputSystem","Gamepad","get_current");pressed=il::Exact("UnityEngine.InputSystem.Controls","ButtonControl","get_isPressed");
    alive=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});
    auto flat=il::Class("Virtuallyz.Syberia.InOut.Flat","FlatView");lastViewField=flat?il::class_get_field_from_name(flat,"<LastInstance>k__BackingField"):nullptr;
    auto method=il::Exact("Virtuallyz.Syberia.Core.InOut","ViewRemappableCommands","TriggerController",{"UnityEngine.InputSystem.Controls.ButtonControl","Virtuallyz.Syberia.Core.InOut.ControllerButtonInputEnum","Virtuallyz.Syberia.Core.InOut.ButtonStateEnum"});
    auto pointer=il::Pointer(method);
    if(!currentPad||!pressed||!alive||!lastViewField||!(il::field_get_flags(lastViewField)&0x10)||il::Type(il::field_get_type(lastViewField))!="Virtuallyz.Syberia.InOut.Flat.FlatView"||!pointer||!Enum("ControllerButtonInputEnum","LS",leftKey)||!Enum("ControllerButtonInputEnum","RS",rightKey)||!Enum("ButtonStateEnum","Idle",idle)||leftKey==rightKey)return false;
    auto create=MH_CreateHook(pointer,&Trigger,(void**)&trigger);auto enable=create==MH_OK?MH_EnableHook(pointer):create;installed=create==MH_OK&&enable==MH_OK;
    Log("Gamepad stick-click shortcuts=%d hook=%d/%d L3(%d)=recenter R3(%d)=first/third; native stick-click actions reserved; F2/F5 retained",installed,create,enable,leftKey,rightKey);return installed;
}
Clicks Poll(uint64_t unityFrame){
    if(!installed||unityFrame==lastFrame)return {};lastFrame=unityFrame;bool previous=il::failed;il::failed=false;
    void* view{};il::field_static_get_value(lastViewField,&view);void* liveArgs[]={view};if(view&&!il::Value<bool>(il::Invoke(alive,nullptr,liveArgs)))view=nullptr;
    auto pad=view?il::Call(view,"get_DetectedGamepad"):nullptr;if(!pad&&view)pad=il::Call(view,"GetCurrentGamepad");if(!pad)pad=il::Invoke(currentPad);
    DWORD focus{};GetWindowThreadProcessId(GetForegroundWindow(),&focus);
    auto left=pad?il::Call(pad,"get_leftStickButton"):nullptr;auto right=pad?il::Call(pad,"get_rightStickButton"):nullptr;
    bool l=left&&il::Value<bool>(il::Invoke(pressed,left)),r=right&&il::Value<bool>(il::Invoke(pressed,right));
    if(pad!=lastPad){edges.Update(false,l,r);lastPad=pad;}
    auto result=edges.Update(pad&&left&&right&&!il::failed&&focus==GetCurrentProcessId(),l,r);
    if(result.recenter)Log("L3 recenter shortcut");if(result.toggleCamera)Log("R3 camera-toggle shortcut");
    il::failed=previous;return result;
}
}
