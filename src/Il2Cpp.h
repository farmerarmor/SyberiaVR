#pragma once
#include "Log.h"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>
#include <unordered_map>
namespace il {
struct Object { void* klass; void* monitor; };
struct Array : Object { void* bounds; uintptr_t length; void* items[1]; };
#define API(ret,name,...) inline ret (*name)(__VA_ARGS__)
API(void*,domain_get);
API(void*,thread_attach,void*);
API(void,thread_detach,void*);
API(void**,domain_get_assemblies,void*,size_t*);
API(void*,assembly_get_image,void*);
API(const char*,image_get_name,void*);
API(size_t,image_get_class_count,void*);
API(void*,image_get_class,void*,size_t);
API(void*,class_from_name,void*,const char*,const char*);
API(void*,class_get_parent,void*);
API(const char*,class_get_name,void*);
API(const char*,class_get_namespace,void*);
API(void*,class_get_methods,void*,void**);
API(const char*,method_get_name,void*);
API(uint32_t,method_get_param_count,void*);
API(void*,method_get_param,void*,uint32_t);
API(void*,method_get_return_type,void*);
API(uint32_t,method_get_flags,void*,uint32_t*);
API(void*,class_get_fields,void*,void**);
API(void*,class_get_nested_types,void*,void**);
API(const char*,field_get_name,void*);
API(size_t,field_get_offset,void*);
API(uint32_t,field_get_flags,void*);
API(void*,field_get_type,void*);
API(void,field_get_value,void*,void*,void*);
API(void,field_set_value,void*,void*,void*);
API(void,field_set_value_object,void*,void*,void*);
API(void,field_static_get_value,void*,void*);
API(int,class_value_size,void*,uint32_t*);
API(void*,class_get_field_from_name,void*,const char*);
API(void*,runtime_invoke,void*,void*,void**,void**);
API(void*,resolve_icall,const char*);
API(void*,object_unbox,void*);
API(char*,type_get_name,void*);
API(void,free,void*);
API(void*,object_new,void*);
API(void*,class_get_type,void*);
API(void*,type_get_object,void*);
API(void*,string_new,const char*);
API(uint32_t,gchandle_new,void*,bool);
API(void*,gchandle_get_target,uint32_t);
API(void,gchandle_free,uint32_t);
#undef API
inline bool Init() {
    HMODULE m=GetModuleHandleW(L"GameAssembly.dll"); if(!m)return false;
#define LOAD(name) name=reinterpret_cast<decltype(name)>(GetProcAddress(m,"il2cpp_" #name)); if(!name){Log("Missing IL2CPP API %s",#name);return false;}
    LOAD(domain_get);LOAD(thread_attach);LOAD(thread_detach);LOAD(domain_get_assemblies);LOAD(assembly_get_image);LOAD(image_get_name);LOAD(image_get_class_count);LOAD(image_get_class);
    LOAD(class_from_name);LOAD(class_get_parent);LOAD(class_get_name);LOAD(class_get_namespace);LOAD(class_get_methods);LOAD(method_get_name);LOAD(method_get_param_count);LOAD(method_get_param);LOAD(method_get_return_type);LOAD(method_get_flags);
    LOAD(class_get_fields);LOAD(class_get_nested_types);LOAD(field_get_name);LOAD(field_get_offset);LOAD(field_get_flags);LOAD(field_get_type);LOAD(field_get_value);LOAD(field_set_value);LOAD(field_set_value_object);LOAD(field_static_get_value);LOAD(class_value_size);LOAD(class_get_field_from_name);
    LOAD(runtime_invoke);LOAD(resolve_icall);LOAD(object_unbox);LOAD(type_get_name);LOAD(free);LOAD(object_new);LOAD(class_get_type);LOAD(type_get_object);LOAD(string_new);LOAD(gchandle_new);LOAD(gchandle_get_target);LOAD(gchandle_free);
#undef LOAD
    return domain_get()!=nullptr;
}
inline const std::string& Type(void* t) {
    static const std::string empty;
    thread_local std::unordered_map<void*,std::string> cache;
    if(!t)return empty;if(auto found=cache.find(t);found!=cache.end())return found->second;
    char* text=type_get_name(t);if(!text)return empty;
    std::string name=text;free(text);if(name.empty())return empty;
    return cache.emplace(t,std::move(name)).first->second;
}
inline void* Class(const char* ns,const char* name) {
    // IL2CPP metadata remains stable for this process/domain. Cache successes;
    // retry misses so an assembly that finishes loading later remains visible.
    thread_local std::unordered_map<std::string,void*> cache;
    std::string key=std::string(ns)+"\x1f"+name;
    if(auto found=cache.find(key);found!=cache.end())return found->second;
    size_t count{};void** assemblies=domain_get_assemblies(domain_get(),&count);
    for(size_t i=0;i<count;++i)if(void* c=class_from_name(assembly_get_image(assemblies[i]),ns,name)){cache.emplace(std::move(key),c);return c;}
    return nullptr;
}
inline void* Exact(void* cls,const char* name,std::initializer_list<const char*> types={}) {
    thread_local std::unordered_map<std::string,void*> cache;
    std::string key=std::to_string((uintptr_t)cls)+":"+name;for(auto t:types)key+=std::string("|")+t;
    if(auto found=cache.find(key);found!=cache.end())return found->second;
    for(void* c=cls;c;c=class_get_parent(c)){void* it{};while(auto m=class_get_methods(c,&it)){
        if(strcmp(method_get_name(m),name)||method_get_param_count(m)!=types.size())continue;
        bool match=true;uint32_t i{};for(auto t:types)if(Type(method_get_param(m,i++))!=t)match=false;
        if(match){cache.emplace(key,m);return m;}
    }}cache.emplace(key,nullptr);return nullptr;
}
inline void* Exact(const char* ns,const char* cls,const char* name,std::initializer_list<const char*> types={}) { return Exact(Class(ns,cls),name,types); }
inline void* Pointer(void* m) {
    if(!m)return nullptr;void* p=*(void**)m;MEMORY_BASIC_INFORMATION memory{};
    if(!p||!VirtualQuery(p,&memory,sizeof(memory))||memory.AllocationBase!=GetModuleHandleW(L"GameAssembly.dll")||!(memory.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)))return nullptr;
    return p;
}
inline thread_local bool failed{};
inline void* Invoke(void* method,void* self=nullptr,void** args=nullptr,bool* success=nullptr){
    if(success)*success=false;
    if(!method){failed=true;Log("Missing method invocation");return nullptr;}
    void* exception{};void* result=runtime_invoke(method,self,args,&exception);
    if(exception){failed=true;Log("Managed exception method=%s type=%s",method_get_name(method),class_get_name(((Object*)exception)->klass));return nullptr;}
    if(success)*success=true;return result;
}
inline void* Call(void* self,const char* name,std::initializer_list<const char*> types={},void** args=nullptr,bool* success=nullptr){
    if(!self)return nullptr;auto cls=((Object*)self)->klass;auto method=Exact(cls,name,types);
    if(!method)Log("Missing method %s.%s::%s (%zu parameters)",class_get_namespace(cls),class_get_name(cls),name,types.size());
    return Invoke(method,self,args,success);
}
template<class T> inline T Value(void* obj){return obj?*(T*)object_unbox(obj):T{};}
inline bool Field(void* obj,const char* name,void* value){
    if(!obj)return false;
    for(auto c=((Object*)obj)->klass;c;c=class_get_parent(c))if(auto f=class_get_field_from_name(c,name)){field_set_value(obj,f,value);return true;}return false;
}
inline bool ReferenceField(void* obj,const char* name,void* value){
    if(!obj)return false;for(auto c=((Object*)obj)->klass;c;c=class_get_parent(c))if(auto f=class_get_field_from_name(c,name)){field_set_value_object(obj,f,value);return true;}return false;
}
inline std::string Text(void* str){
    if(!str)return {};auto stringLength=(int(*)(void*))GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"),"il2cpp_string_length");auto stringChars=(const wchar_t*(*)(void*))GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"),"il2cpp_string_chars");
    if(!stringLength||!stringChars)return {};int n=stringLength(str);int size=WideCharToMultiByte(CP_UTF8,0,stringChars(str),n,nullptr,0,nullptr,nullptr);std::string result(size,'\0');WideCharToMultiByte(CP_UTF8,0,stringChars(str),n,result.data(),size,nullptr,nullptr);return result;
}
inline void Dump(const char* ns,const char* name){
    void* c=Class(ns,name);Log("Class %s.%s = %p",ns,name,c);if(!c)return;
    void* it{};while(auto m=class_get_methods(c,&it)){
        std::string params;for(uint32_t i=0;i<method_get_param_count(m);++i){if(i)params+=", ";params+=Type(method_get_param(m,i));}
        Log("  method %s %s(%s) ptr=%p flags=%x",Type(method_get_return_type(m)).c_str(),method_get_name(m),params.c_str(),Pointer(m),method_get_flags(m,nullptr));
    }
    it=nullptr;while(auto f=class_get_fields(c,&it))Log("  field %s %s offset=%zu",Type(field_get_type(f)).c_str(),field_get_name(f),field_get_offset(f));
}
}
