#include "ScriptedCameraContext.h"
#include "ScriptedCameraPolicy.h"
#include "NativeAnimationContext.h"
#include "Il2Cpp.h"

namespace scriptedcamera {namespace {
void* movementField{};void* sitField{};void* cameraClass{};void* vcamClass{};void* brainClass{};
void* listField{};void* itemsField{};void* countField{};
bool reported{},lastActive{};
void* Field(void* object,const char* name,const char* type){
    if(!object)return nullptr;
    for(auto cls=((il::Object*)object)->klass;cls;cls=il::class_get_parent(cls))
        if(auto field=il::class_get_field_from_name(cls,name))
            if(!(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))==type)return field;
    return nullptr;
}
bool CameraOwner(void* owner){
    for(auto cls=((il::Object*)owner)->klass;cls;cls=il::class_get_parent(cls))
        if(cls==cameraClass||cls==vcamClass||cls==brainClass)return true;
    return false;
}
}
void Initialize(){
    nativeanimation::Initialize();
    auto view=il::Class("Virtuallyz.Syberia.Core.InOut","View");
    auto field=view?il::class_get_field_from_name(view,"MovementPreventers"):nullptr;
    if(field&&(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))=="Virtuallyz.PreventersList<System.Object>")movementField=field;
    auto player=il::Class("Virtuallyz.Syberia.Core.Characters","Player");field=player?il::class_get_field_from_name(player,"sitMode"):nullptr;
    if(field&&!(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))=="System.Boolean")sitField=field;
    cameraClass=il::Class("Virtuallyz.Syberia.InOut.Flat.Cameras","CameraPosition");
    vcamClass=il::Class("Cinemachine","CinemachineVirtualCameraBase");brainClass=il::Class("Cinemachine","CinemachineBrain");
    Log("Scripted camera ownership metadata movement=%d sit=%d cameraExclusions=%d; native script transitions yield before conversation",movementField!=nullptr,sitField!=nullptr,cameraClass&&vcamClass&&brainClass);
}
bool Active(void* player){
    State state;void* owner{};
    state.animationOwned=player&&nativeanimation::Active(player);
    if(player&&sitField)il::field_get_value(player,sitField,&state.sitting);
    // Only the shared native movement-preventer list denotes script ownership.
    // Controller/mouse-specific blocks and ordinary camera blends are excluded.
    if(movementField&&cameraClass&&vcamClass&&brainClass){
        void* preventers{};il::field_static_get_value(movementField,&preventers);
        if(preventers&&!listField)listField=Field(preventers,"list","System.Collections.Generic.List<System.Object>");
        void* list{};if(preventers&&listField)il::field_get_value(preventers,listField,&list);
        if(list){
            if(!itemsField)itemsField=Field(list,"_items","System.Object[]");
            if(!countField)countField=Field(list,"_size","System.Int32");
            il::Array* items{};int count{};if(itemsField)il::field_get_value(list,itemsField,&items);if(countField)il::field_get_value(list,countField,&count);
            if(items&&count>0&&count<=256&&uintptr_t(count)<=items->length)
                for(int i=0;i<count;++i){auto item=items->items[i];if(ActionOwner(item!=nullptr,item&&CameraOwner(item))){state.actionPreventsMovement=true;owner=item;break;}}
        }
    }
    bool active=state.ShouldYield();if(!reported||active!=lastActive){
        auto cls=owner?((il::Object*)owner)->klass:nullptr;
        Log("Scripted camera yield=%d sitting=%d nativeAction=%d animationOwner=%d owner=%s.%s",active,state.sitting,state.actionPreventsMovement,state.animationOwned,cls?il::class_get_namespace(cls):"",cls?il::class_get_name(cls):"");
        reported=true;lastActive=active;
    }
    return active;
}
}
