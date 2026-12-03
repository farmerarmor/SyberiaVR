#include "Il2Cpp.h"
#include <cassert>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <cstdio>
namespace {
std::atomic<unsigned> scans{},names{},released{};bool available{};
void* assembly=(void*)1;void* result=(void*)2;
void* Domain(){return (void*)3;}
void** Assemblies(void*,size_t* count){++scans;*count=1;return &assembly;}
void* Image(void* value){return value;}
void* Find(void*,const char* ns,const char* name){if(!strcmp(ns,"CacheA")&&!strcmp(name,"Class"))return result;if(!strcmp(ns,"CacheB")&&!strcmp(name,"Class"))return (void*)4;if(!strcmp(name,"Late")&&available)return (void*)5;return nullptr;}
char* Name(void* type){++names;return type==(void*)6?_strdup("Long.Namespace.Type<System.Object>"):nullptr;}
void Release(void* value){++released;std::free(value);}
}
int main(){
    il::domain_get=Domain;il::domain_get_assemblies=Assemblies;il::assembly_get_image=Image;il::class_from_name=Find;il::type_get_name=Name;il::free=Release;
    for(int i=0;i<1000;++i)assert(il::Class("CacheA","Class")==result);assert(scans==1);
    assert(il::Class("CacheB","Class")== (void*)4&&scans==2);
    assert(!il::Class("CacheA","Late"));available=true;assert(il::Class("CacheA","Late")== (void*)5);assert(scans==4);
    for(int i=0;i<1000;++i)assert(il::Type((void*)6)=="Long.Namespace.Type<System.Object>");assert(names==1&&released==1);
    assert(il::Type((void*)7).empty());assert(il::Type((void*)7).empty());assert(names==3);
    std::thread other([]{assert(il::Class("CacheA","Class")==result);assert(il::Type((void*)6)=="Long.Namespace.Type<System.Object>");});other.join();
    assert(scans==5&&names==4&&released==2);
    puts("Immutable class/type hits avoid repeated metadata scans/allocations; namespaces, late loads and independent threads remain correct.");
}
