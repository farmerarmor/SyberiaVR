#include "FogCards.h"
#include "Il2Cpp.h"

namespace fogcards {namespace {
constexpr auto FogShader="Shader Graphs/SG_FogCards";
struct Entry {uint32_t renderer{};bool changed{};};
std::vector<Entry> entries;
void* findAll{};void* getEnabled{};void* setEnabled{};
bool installed{},enabled=true,refresh=true;uint64_t signature{},refreshAt{},reportAt{};unsigned changed{},restored{},failures{},cacheGeneration{};
void* Target(uint32_t root){return root?il::gchandle_get_target(root):nullptr;}
void* Get(void* object,const char* name){return object?il::Call(object,name):nullptr;}
bool Invoke(void* method,void* self,void** args){bool ok{};il::Invoke(method,self,args,&ok);return ok;}
bool Alive(void* object){static auto method=il::Exact("UnityEngine","Object","IsNativeObjectAlive",{"UnityEngine.Object"});void* args[]={object};bool ok{};return object&&il::Value<bool>(il::Invoke(method,nullptr,args,&ok))&&ok;}
std::string Name(void* object){return il::Text(Get(object,"get_name"));}
void Restore(){
    bool yes=true;void* args[]={&yes};
    for(auto& entry:entries)if(entry.changed){auto renderer=Target(entry.renderer);if(!Alive(renderer)){entry.changed=false;continue;}
        if(Invoke(setEnabled,renderer,args)){entry.changed=false;++restored;}else {++failures;enabled=false;}
    }
}
bool Cache(il::Array* all){
    Restore();for(auto& entry:entries)if(entry.changed)return false;
    for(auto& entry:entries)il::gchandle_free(entry.renderer);entries.clear();if(!all||all->length>65536)return false;
    for(uintptr_t i=0;i<all->length;++i){auto renderer=all->items[i];if(!Alive(renderer))continue;auto materials=(il::Array*)Get(renderer,"get_sharedMaterials");if(!materials||materials->length>32)continue;
        bool matches{};for(uintptr_t j=0;j<materials->length;++j)if(Name(Get(materials->items[j],"get_shader"))==FogShader)matches=true;
        if(matches){auto root=il::gchandle_new(renderer,false);if(!root)return false;entries.push_back({root,false});}
    }
    ++cacheGeneration;Log("Fog-card mesh cache generation=%u renderers=%zu exactShader=%s",cacheGeneration,entries.size(),FogShader);return !il::failed;
}
}
bool Install(){
    auto ini=modulePath.parent_path()/L"SyberiaVR.ini";enabled=GetPrivateProfileIntW(L"Effects",L"HideFogCards",1,ini.c_str())!=0;
    findAll=il::Exact("UnityEngine","Resources","FindObjectsOfTypeAll",{"System.Type"});getEnabled=il::Exact("UnityEngine","Renderer","get_enabled");setEnabled=il::Exact("UnityEngine","Renderer","set_enabled",{"System.Boolean"});
    installed=findAll&&getEnabled&&setEnabled;Log("Fog-card pre-cull mesh suppression available=%d hide=%d exactShader=%s; F11 compares",installed,enabled,FogShader);return installed;
}
void Prepare(){
    if(!installed)return;bool previous=il::failed;il::failed=false;Restore();
    if(enabled){
        auto now=GetTickCount64();if(refresh||now>=refreshAt){auto cls=il::Class("UnityEngine","MeshRenderer");void* args[]={cls?il::type_get_object(il::class_get_type(cls)):nullptr};auto all=(il::Array*)il::Invoke(findAll,nullptr,args);auto root=all?il::gchandle_new(all,false):0;uint64_t next=all?all->length:0;
            if(all&&all->length<65536)for(uintptr_t i=0;i<all->length;++i){auto p=(uint64_t)(uintptr_t)all->items[i];p^=p>>33;p*=0xff51afd7ed558ccdULL;p^=p>>33;next^=p;}
            if(refresh||next!=signature){if(!Cache(all)){enabled=false;++failures;Log("Fog-card mesh cache failed; originals retained");}else signature=next;}
            if(root)il::gchandle_free(root);refresh=false;refreshAt=now+5000;
        }
        bool no=false;void* args[]={&no};for(auto& entry:entries){auto renderer=Target(entry.renderer);if(!Alive(renderer))continue;auto go=Get(renderer,"get_gameObject");if(!il::Value<bool>(Get(go,"get_activeInHierarchy")))continue;
            if(!il::Value<bool>(il::Invoke(getEnabled,renderer)))continue;
            if(Invoke(setEnabled,renderer,args)){entry.changed=true;++changed;}else {++failures;enabled=false;break;}
        }
        if(!enabled||il::failed)Restore();
    }
    il::failed=previous;
}
void End(){bool previous=il::failed;Restore();il::failed=previous;if(installed&&GetTickCount64()>=reportAt){Log("Fog-card pre-cull hide=%d cachedRenderers=%zu disabled=%u restored=%u failures=%u",enabled,entries.size(),changed,restored,failures);changed=restored=failures=0;reportAt=GetTickCount64()+5000;}}
void Toggle(){enabled=!enabled;refresh=enabled;Log("F11 fog-card pre-cull hide=%d available=%d",enabled,installed);}
}
