#include "MenuShortcuts.h"
#include "Il2Cpp.h"

namespace menushortcuts {
namespace {
void* hideRequestsField{};
void* askingField{};
uint32_t ownerRoot{},listRoot{};
bool requested{},applied{};
uint64_t retryAfter{};

void* Target(uint32_t root){
    return root?il::gchandle_get_target(root):nullptr;
}

bool EnsureOwner(){
    if(ownerRoot)return true;
    auto type=il::Class("System","Object");
    auto ctor=il::Exact(type,".ctor");
    auto object=ctor?il::object_new(type):nullptr;
    if(!object)return false;
    bool ok{};
    il::Invoke(ctor,object,nullptr,&ok);
    if(ok)ownerRoot=il::gchandle_new(object,false);
    return ownerRoot!=0;
}

bool ChangeRequest(void* list,bool hide){
    const bool previousFailure=il::failed;
    void* args[]={Target(ownerRoot)};
    bool ok{};
    il::Call(list,hide?"Add":"Remove",{"System.Object"},args,&ok);
    il::failed=previousFailure;
    return ok;
}
}

void Initialize(){
    auto type=il::Class("Virtuallyz.Syberia.Core.Widgets","GameInterfaceOverlayButton");
    auto field=type?il::class_get_field_from_name(type,"<FullHideButtons>k__BackingField"):nullptr;
    if(field&&(il::field_get_flags(field)&0x10)&&
       il::Type(il::field_get_type(field))=="Virtuallyz.FeatureAskersList<System.Object>")
        hideRequestsField=field;
    Log("HUD shortcut visibility available=%d (Ctrl+F10 toggles)",hideRequestsField!=nullptr);
}

void Toggle(){
    if(!hideRequestsField)return;
    requested=!requested;
    retryAfter=0;
    Log("Ctrl+F10 HUD shortcut hide requested=%d",requested);
}

void Update(){
    if(!hideRequestsField||(!requested&&!listRoot))return;

    void* currentList{};
    if(requested)il::field_static_get_value(hideRequestsField,&currentList);
    auto appliedList=Target(listRoot);
    if(applied&&appliedList&&appliedList==currentList){
        bool hiding{};
        il::field_get_value(appliedList,askingField,&hiding);
        if(hiding)return;
    }

    const auto now=GetTickCount64();
    if(now<retryAfter)return;
    if(listRoot&&appliedList!=currentList){
        if(appliedList&&!ChangeRequest(appliedList,false)){
            retryAfter=now+500;
            return;
        }
        il::gchandle_free(listRoot);
        listRoot=0;
        applied=false;
        Log("HUD shortcut hide request released");
    }
    if(!currentList)return;

    if(!listRoot){
        const bool previousFailure=il::failed;
        const bool haveOwner=EnsureOwner();
        il::failed=previousFailure;
        auto field=il::class_get_field_from_name(((il::Object*)currentList)->klass,"isBeingAsked");
        if(!haveOwner||!field||(il::field_get_flags(field)&0x10)||
           il::Type(il::field_get_type(field))!="System.Boolean"){
            retryAfter=now+500;
            return;
        }
        askingField=field;
        listRoot=il::gchandle_new(currentList,false);
        if(!listRoot){
            retryAfter=now+500;
            return;
        }
    }

    applied=ChangeRequest(currentList,true);
    if(applied)Log("HUD shortcut hide request applied");
    else retryAfter=now+500;
}
}
