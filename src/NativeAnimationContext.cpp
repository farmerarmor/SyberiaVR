#include "NativeAnimationContext.h"
#include "NativeAnimationPolicy.h"
#include "Il2Cpp.h"
#include <MinHook.h>

namespace nativeanimation {namespace {
struct Playable {uintptr_t handle{};uint32_t version{},padding{};};static_assert(sizeof(Playable)==16);
void* controllerClass{};void* mxmField{};void* mixerField{};void* layerField{};
void* isValidMethod{};void* inputCountMethod{};void* inputWeightMethod{};void* getFrame{};
uint32_t playerRoot{},controllerRoot{};bool available{},scripted{},reported{},lastActive{};
uint64_t cachedFrame=UINT64_MAX;bool cachedActive{};
void(*originalScripted)(void*,void*);void(*originalWalking)(void*,void*);
void(*originalSlow)(void*,void*);void(*originalForce)(void*,void*);
void(*originalClean)(void*,bool,void*);
void* Target(uint32_t root){return root?il::gchandle_get_target(root):nullptr;}
void Free(uint32_t& root){if(root)il::gchandle_free(root);root=0;}
void Invalidate(){cachedFrame=UINT64_MAX;}
void* Field(void* object,const char* name,const char* type){
    if(!object)return nullptr;
    for(auto c=((il::Object*)object)->klass;c;c=il::class_get_parent(c))
        if(auto f=il::class_get_field_from_name(c,name))
            if(!(il::field_get_flags(f)&0x10)&&il::Type(il::field_get_type(f))==type)return f;
    return nullptr;
}
void* ClassField(void* cls,const char* name,const char* type){
    auto field=cls?il::class_get_field_from_name(cls,name):nullptr;
    return field&&!(il::field_get_flags(field)&0x10)&&il::Type(il::field_get_type(field))==type?field:nullptr;
}
bool Alive(void* object){
    static auto method=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});
    void* args[]={object};return object&&il::Value<bool>(il::Invoke(method,nullptr,args));
}
void Reset(){Free(playerRoot);Free(controllerRoot);scripted=false;reported=false;Invalidate();}
void Bind(void* player){
    if(player==Target(playerRoot))return;Reset();if(!Alive(player))return;
    auto field=Field(player,"characterComponents","Virtuallyz.Syberia.Core.Characters.CharacterComponent[]");
    il::Array* components{};if(field)il::field_get_value(player,field,&components);
    if(!components||components->length>256)return;
    for(uintptr_t i=0;i<components->length;++i){auto item=components->items[i];if(!item)continue;
        bool match{};for(auto cls=((il::Object*)item)->klass;cls;cls=il::class_get_parent(cls))if(cls==controllerClass){match=true;break;}
        if(match&&Alive(item)){playerRoot=il::gchandle_new(player,false);controllerRoot=il::gchandle_new(item,false);return;}
    }
}
void Mode(void* self,bool wanted,const char* source){
    if(self!=Target(controllerRoot))return;
    scripted=wanted;Invalidate();
    Log("Native animation mode=%s source=%s; shared player animation ownership",wanted?"scripted":"locomotion",source);
}
void Scripted(void* self,void* info){Mode(self,true,"UseMecanim");originalScripted(self,info);}
void Walking(void* self,void* info){Mode(self,false,"UseMxM");originalWalking(self,info);}
void Slow(void* self,void* info){Mode(self,false,"UseMxM_Slow");originalSlow(self,info);}
void Force(void* self,void* info){Mode(self,false,"ForceMxM");originalForce(self,info);}
void Clean(void* self,bool destroying,void* info){if(self==Target(controllerRoot))Reset();originalClean(self,destroying,info);}
bool MixerWeight(void* controller,float& weight){
    void* mxm{};il::field_get_value(controller,mxmField,&mxm);if(!Alive(mxm))return false;
    Playable mixer{};int layer{};il::field_get_value(mxm,mixerField,&mixer);il::field_get_value(mxm,layerField,&layer);
    if(!mixer.handle||layer<0||layer>64)return false;
    void* validArgs[]={&mixer};bool ok{};
    auto valid=il::Invoke(isValidMethod,nullptr,validArgs,&ok);if(!ok||!il::Value<bool>(valid))return false;
    auto count=il::Invoke(inputCountMethod,nullptr,validArgs,&ok);if(!ok||layer>=il::Value<int>(count))return false;
    void* weightArgs[]={&mixer,&layer};auto result=il::Invoke(inputWeightMethod,nullptr,weightArgs,&ok);
    if(!ok)return false;weight=il::Value<float>(result);return std::isfinite(weight);
}
}
void Initialize(){
    controllerClass=il::Class("Virtuallyz.Syberia.CharactersComponents.Movement.MotionMaching","PlayerAnimatorMxMMovement");
    mxmField=ClassField(controllerClass,"mxmAnimator","MxM.MxMAnimator");
    auto mxm=il::Class("MxM","MxMAnimator");
    mixerField=ClassField(mxm,"m_animationLayerMixer","UnityEngine.Animations.AnimationLayerMixerPlayable");
    layerField=ClassField(mxm,"m_animControllerLayer","System.Int32");
    auto handle=il::Class("UnityEngine.Playables","PlayableHandle");
    isValidMethod=il::Exact(handle,"IsValid_Injected",{"UnityEngine.Playables.PlayableHandle&"});
    inputCountMethod=il::Exact(handle,"GetInputCount_Injected",{"UnityEngine.Playables.PlayableHandle&"});
    inputWeightMethod=il::Exact(handle,"GetInputWeightFromIndex_Injected",{"UnityEngine.Playables.PlayableHandle&","System.Int32"});
    getFrame=il::Exact("UnityEngine","Time","get_frameCount");
    uint32_t alignment{};auto mixer=il::Class("UnityEngine.Animations","AnimationLayerMixerPlayable");
    bool layout=handle&&mixer&&il::class_value_size(handle,&alignment)==sizeof(Playable)&&il::class_value_size(mixer,&alignment)==sizeof(Playable);
    bool methods=isValidMethod&&inputCountMethod&&inputWeightMethod&&getFrame;
    if(methods)methods=il::Type(il::method_get_return_type(isValidMethod))=="System.Boolean"&&il::Type(il::method_get_return_type(inputCountMethod))=="System.Int32"&&il::Type(il::method_get_return_type(inputWeightMethod))=="System.Single"&&
        (il::method_get_flags(isValidMethod,nullptr)&0x10)&&(il::method_get_flags(inputCountMethod,nullptr)&0x10)&&(il::method_get_flags(inputWeightMethod,nullptr)&0x10);
    Log("Native animation metadata controller=%d fields=%d playableLayout=%d weightAPI=%d",controllerClass!=nullptr,mxmField&&mixerField&&layerField,layout,methods);
    if(!controllerClass||!mxmField||!mixerField||!layerField||!layout||!methods)return;
    const char* names[]={"UseMecanim","UseMxM","UseMxM_Slow","ForceMxM","Clean"};
    void* hooks[]={(void*)&Scripted,(void*)&Walking,(void*)&Slow,(void*)&Force,(void*)&Clean};
    void** originals[]={(void**)&originalScripted,(void**)&originalWalking,(void**)&originalSlow,(void**)&originalForce,(void**)&originalClean};
    void* targets[5]{};unsigned created{},enabled{};
    for(unsigned i=0;i<5;++i){auto method=i==4?il::Exact(controllerClass,names[i],{"System.Boolean"}):il::Exact(controllerClass,names[i]);targets[i]=il::Pointer(method);
        if(!targets[i]||il::Type(il::method_get_return_type(method))!="System.Void"||(il::method_get_flags(method,nullptr)&0x10)||MH_CreateHook(targets[i],hooks[i],originals[i])!=MH_OK)break;++created;}
    if(created==5)for(unsigned i=0;i<5;++i){if(MH_EnableHook(targets[i])!=MH_OK)break;++enabled;}
    if(enabled!=5){for(unsigned i=0;i<enabled;++i)MH_DisableHook(targets[i]);for(unsigned i=0;i<created;++i)MH_RemoveHook(targets[i]);Log("Native animation ownership observer unavailable created=%u enabled=%u",created,enabled);return;}
    available=true;Log("Native animation ownership ready; common scripted/locomotion mode plus actual controller blend weight; no object or clip-name filters");
}
bool Active(void* player){
    if(!available)return false;bool previousFailure=il::failed;il::failed=false;
    Bind(player);auto controller=Target(controllerRoot);
    if(!Alive(player)||!Alive(controller)){Reset();il::failed=previousFailure;return false;}
    auto frame=(uint64_t)(uint32_t)il::Value<int>(il::Invoke(getFrame));
    if(frame==cachedFrame){il::failed=previousFailure;return cachedActive;}
    float weight{};bool valid=MixerWeight(controller,weight);bool active=OwnsCamera(scripted,valid,weight);
    cachedFrame=frame;cachedActive=active;
    if(!reported||active!=lastActive){Log("Native animation camera yield=%d scriptedMode=%d mixerValid=%d controllerWeight=%.6f",active,scripted,valid,weight);reported=true;lastActive=active;}
    il::failed=previousFailure;return active;
}
void ClearPlayer(){Reset();}
}
