#include "ShaderHunterGuard.h"
#include "ShaderHunterProtocol.h"
#include "ShaderBlocklist.h"
#include "ShaderHunterSave.h"
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <MinHook.h>
#include <wrl/client.h>
#include <share.h>
#include <array>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <atomic>
#ifdef SYBERIA_HUNTER_SELFTEST
#include <thread>
#endif

namespace {
using namespace syberia::hunter;
using Microsoft::WRL::ComPtr;
HMODULE self{};ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> immediate;
Shared* shared{};HANDLE mapping{};std::filesystem::path directory;
std::filesystem::path blocklistPath;
Blocklist blocked;
std::mutex tableLock,contextLock,hookLock;
std::mutex contextInstallLock;
std::atomic<uint32_t> contextRefreshes{},contextRefreshFailures{};
std::unordered_map<IUnknown*,uint32_t> ids;std::unordered_map<void*,void*> originals;
std::vector<std::vector<unsigned char>> codes(Capacity);size_t storedBytes{};
constexpr size_t ByteBudget=128*1024*1024;
constexpr unsigned ContextSlots[]={11,9,69,23,60,64,12,13,20,21,24,38,39,40,41,42,58,110,114};
struct Context {bool ours{},deferred{};ComPtr<ID3D11DeviceContext> object;std::array<std::atomic<uint32_t>,StageCount> bound{};std::atomic<UINT> topology{};std::array<std::array<std::atomic<void*>,8>,std::size(ContextSlots)> knownMethods{};};
std::unordered_map<ID3D11DeviceContext*,std::unique_ptr<Context>> contexts;
void RefreshContext(ID3D11DeviceContext* context);
struct Policy {bool collect{};uint32_t stageMask{};uint64_t revision{};std::vector<uint8_t> disabled;};
std::atomic<std::shared_ptr<const Policy>> policy{std::make_shared<Policy>()};
std::atomic<uint64_t> savedRevision{};
#ifdef SYBERIA_HUNTER_SELFTEST
std::atomic<uint64_t> identityHits{},identityLookups{},policyBuilds{},topologyQueries{};
HANDLE snapshotIOEntered{},snapshotIOContinue{};std::atomic<bool> pauseSnapshotIO{};
std::atomic<uint64_t> catalogDumps{};
#endif
thread_local bool internal{};
HRESULT(STDMETHODCALLTYPE* present)(IDXGISwapChain*,UINT,UINT);
std::atomic<bool> installed{};
uint64_t Hash(const void* bytes,size_t size){uint64_t h=14695981039346656037ull;for(size_t i=0;i<size;++i){h^=((const unsigned char*)bytes)[i];h*=1099511628211ull;}return h;}
uint32_t Identify(uint32_t stage,IUnknown* shader,const void* bytes=nullptr,size_t size=0){
    if(!shader||stage>=StageCount)return 0;
    // The catalog AddRefs every identified shader for its lifetime, so a cached
    // address cannot be recycled for another shader. Never skip bytecode input.
    struct Cache {Shared* owner{};std::array<IUnknown*,StageCount> objects{};std::array<uint32_t,StageCount> ids{};};
    thread_local Cache cache;
    if(cache.owner!=shared){cache={};cache.owner=shared;}
    if(!bytes&&cache.objects[stage]==shader&&cache.ids[stage]){
#ifdef SYBERIA_HUNTER_SELFTEST
        ++identityHits;
#endif
        return cache.ids[stage];
    }
#ifdef SYBERIA_HUNTER_SELFTEST
    ++identityLookups;
#endif
    std::lock_guard lock(tableLock);auto found=ids.find(shader);uint32_t id=found==ids.end()?0:found->second;
    if(!id){auto n=shared->count.load();if(n>=Capacity){++shared->overflow;return 0;}id=n+1;auto& e=shared->entries[n];e.id=id;e.stage=stage;e.pointer=(uintptr_t)shader;shader->AddRef();ids.emplace(shader,id);shared->count.store(n+1,std::memory_order_release);}
    auto& entry=shared->entries[id-1];if(bytes&&size&&size<=8*1024*1024&&!entry.hash){entry.hash=Hash(bytes,size);entry.byteSize=(uint32_t)size;if(storedBytes+size<=ByteBudget){auto p=(const unsigned char*)bytes;codes[id-1].assign(p,p+size);storedBytes+=size;entry.hasBytecode=1;}}
    if(entry.hash&&blocked.contains({entry.stage,entry.hash,entry.byteSize})&&!entry.saved.exchange(1)){entry.disabled=1;savedRevision.fetch_add(1,std::memory_order_release);}
    cache.objects[stage]=shader;cache.ids[stage]=id;
    return id;
}
Context* State(ID3D11DeviceContext* context){
    thread_local ID3D11DeviceContext* cached{};thread_local Context* state{};if(context==cached)return state;
    std::lock_guard lock(contextLock);auto& entry=contexts[context];if(!entry){entry=std::make_unique<Context>();ComPtr<ID3D11Device> owner;context->GetDevice(&owner);entry->ours=owner.Get()==device.Get();entry->deferred=context->GetType()==D3D11_DEVICE_CONTEXT_DEFERRED;entry->object=context;}
    cached=context;state=entry.get();return state;
}
constexpr unsigned SetSlots[]={11,9,69,23,60,64},CreateSlots[]={12,15,18,13,16,17};
using SetFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,IUnknown*,ID3D11ClassInstance*const*,UINT);
using CreateFn=HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*,const void*,SIZE_T,ID3D11ClassLinkage*,IUnknown**);
template<unsigned S>void Set(SetFn original,ID3D11DeviceContext* context,IUnknown* shader,ID3D11ClassInstance*const* instances,UINT count){
    original(context,shader,instances,count);if(internal)return;auto state=State(context);if(state->ours){auto id=Identify(S,shader);state->bound[S]=id;if(id)++shared->entries[id-1].binds;RefreshContext(context);}
}
template<unsigned S>HRESULT Create(CreateFn original,ID3D11Device* owner,const void* bytes,SIZE_T size,ID3D11ClassLinkage* linkage,IUnknown** shader){
    auto result=original(owner,bytes,size,linkage,shader);if(!internal&&(!device||owner==device.Get())&&SUCCEEDED(result)&&shader&&*shader)Identify(S,*shader,bytes,size);return result;
}
using SOFn=HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*,const void*,SIZE_T,const D3D11_SO_DECLARATION_ENTRY*,UINT,const UINT*,UINT,UINT,ID3D11ClassLinkage*,ID3D11GeometryShader**);
HRESULT CreateSO(SOFn original,ID3D11Device* owner,const void* bytes,SIZE_T size,const D3D11_SO_DECLARATION_ENTRY* declaration,UINT count,const UINT* strides,UINT buffers,UINT stream,ID3D11ClassLinkage* linkage,ID3D11GeometryShader** shader){auto result=original(owner,bytes,size,declaration,count,strides,buffers,stream,linkage,shader);if(!internal&&(!device||owner==device.Get())&&SUCCEEDED(result)&&shader&&*shader)Identify(GS,*shader,bytes,size);return result;}
bool ReloadBlocklist(std::string& error){
    Blocklist next;if(!ReadBlocklist(blocklistPath,next,error))return false;std::lock_guard lock(tableLock);if(next==blocked)return true;blocked=std::move(next);
    for(uint32_t i=0;i<shared->count.load();++i){auto& e=shared->entries[i];bool saved=e.hash&&blocked.contains({e.stage,e.hash,e.byteSize});if(e.saved.exchange(saved)!=uint32_t(saved))e.disabled=saved;}
    savedRevision.fetch_add(1,std::memory_order_release);
    return true;
}
void SnapshotPolicy(){
    bool collecting=GetTickCount64()<shared->leaseUntil.load();
    auto current=policy.load(std::memory_order_acquire);
    if(!collecting&&!current->collect&&current->disabled.size()==shared->count.load(std::memory_order_acquire)&&current->revision==savedRevision.load(std::memory_order_acquire))return;
    std::lock_guard lock(tableLock);
    auto next=std::make_shared<Policy>();next->collect=GetTickCount64()<shared->leaseUntil.load();auto count=shared->count.load(std::memory_order_acquire);next->disabled.resize(count);
    next->revision=savedRevision.load(std::memory_order_acquire);
    for(uint32_t i=0;i<count;++i){auto& e=shared->entries[i];next->disabled[i]=next->collect?e.disabled.load()!=0:e.saved.load()!=0;if(next->disabled[i])next->stageMask|=1u<<e.stage;}
    policy.store(next,std::memory_order_release);
#ifdef SYBERIA_HUNTER_SELFTEST
    ++policyBuilds;
#endif
}
uint32_t Actual(ID3D11DeviceContext* context,unsigned stage){
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11ComputeShader> cs;ComPtr<ID3D11GeometryShader> gs;ComPtr<ID3D11HullShader> hs;ComPtr<ID3D11DomainShader> ds;
    switch(stage){case VS:context->VSGetShader(&vs,nullptr,nullptr);return Identify(stage,vs.Get());case PS:context->PSGetShader(&ps,nullptr,nullptr);return Identify(stage,ps.Get());case CS:context->CSGetShader(&cs,nullptr,nullptr);return Identify(stage,cs.Get());case GS:context->GSGetShader(&gs,nullptr,nullptr);return Identify(stage,gs.Get());case HS:context->HSGetShader(&hs,nullptr,nullptr);return Identify(stage,hs.Get());case DS:context->DSGetShader(&ds,nullptr,nullptr);return Identify(stage,ds.Get());}return 0;
}
bool Skip(ID3D11DeviceContext* context,bool compute){
    if(internal)return false;auto state=State(context);if(!state->ours)return false;if(compute)++shared->dispatches;else ++shared->draws;
    auto snapshot=policy.load(std::memory_order_acquire);if(!snapshot->collect&&!snapshot->stageMask)return false;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    bool needTopology=!compute&&(snapshot->collect||(snapshot->stageMask&((1u<<HS)|(1u<<DS))));
    if(needTopology){if(state->deferred)topology=(D3D11_PRIMITIVE_TOPOLOGY)state->topology.load();else {
#ifdef SYBERIA_HUNTER_SELFTEST
        ++topologyQueries;
#endif
        context->IAGetPrimitiveTopology(&topology);
    }}
    bool skip{};for(unsigned s=0;s<StageCount;++s){if((s==CS)!=compute)continue;if((s==HS||s==DS)&&(topology<33||topology>64))continue;
        if(!snapshot->collect&&!(snapshot->stageMask&(1u<<s)))continue;
        auto id=state->deferred?state->bound[s].load():Actual(context,s);if(!id)continue;auto& entry=shared->entries[id-1];++entry.uses;if(id<=snapshot->disabled.size()&&snapshot->disabled[id-1]){++entry.skipped;skip=true;}
    }
    if(skip){if(compute)++shared->skippedDispatches;else ++shared->skippedDraws;}return skip;
}
using DrawFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT);using IndexedFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,INT);using InstancedFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,UINT,UINT);using IndexedInstancedFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,UINT,INT,UINT);using AutoFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);using IndirectFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Buffer*,UINT);using DispatchFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,UINT);
void Draw(DrawFn original,ID3D11DeviceContext* c,UINT n,UINT start){if(!Skip(c,false))original(c,n,start);RefreshContext(c);}
void Indexed(IndexedFn original,ID3D11DeviceContext* c,UINT n,UINT start,INT vertex){if(!Skip(c,false))original(c,n,start,vertex);RefreshContext(c);}
void Instanced(InstancedFn original,ID3D11DeviceContext* c,UINT n,UINT count,UINT start,UINT first){if(!Skip(c,false))original(c,n,count,start,first);RefreshContext(c);}
void IndexedInstanced(IndexedInstancedFn original,ID3D11DeviceContext* c,UINT n,UINT count,UINT start,INT vertex,UINT first){if(!Skip(c,false))original(c,n,count,start,vertex,first);RefreshContext(c);}
void Auto(AutoFn original,ID3D11DeviceContext* c){if(!Skip(c,false))original(c);RefreshContext(c);}
void Indirect(IndirectFn original,ID3D11DeviceContext* c,ID3D11Buffer* buffer,UINT offset){if(!Skip(c,false))original(c,buffer,offset);RefreshContext(c);}
void IndexedIndirect(IndirectFn original,ID3D11DeviceContext* c,ID3D11Buffer* buffer,UINT offset){if(!Skip(c,false))original(c,buffer,offset);RefreshContext(c);}
void Dispatch(DispatchFn original,ID3D11DeviceContext* c,UINT x,UINT y,UINT z){if(!Skip(c,true))original(c,x,y,z);RefreshContext(c);}
void DispatchIndirect(IndirectFn original,ID3D11DeviceContext* c,ID3D11Buffer* buffer,UINT offset){if(!Skip(c,true))original(c,buffer,offset);RefreshContext(c);}
using TopologyFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,D3D11_PRIMITIVE_TOPOLOGY);
void Topology(TopologyFn original,ID3D11DeviceContext* c,D3D11_PRIMITIVE_TOPOLOGY topology){original(c,topology);if(!internal)State(c)->topology=topology;RefreshContext(c);}
void Clear(AutoFn original,ID3D11DeviceContext* c){original(c);if(!internal)for(auto& id:State(c)->bound)id=0;RefreshContext(c);}
using FinishFn=HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,BOOL,ID3D11CommandList**);
HRESULT Finish(FinishFn original,ID3D11DeviceContext* c,BOOL restore,ID3D11CommandList** list){auto hr=original(c,restore,list);if(!restore)for(auto& id:State(c)->bound)id=0;RefreshContext(c);return hr;}
using ExecuteFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11CommandList*,BOOL);
void Execute(ExecuteFn original,ID3D11DeviceContext* c,ID3D11CommandList* list,BOOL restore){original(c,list,restore);if(!restore&&!internal)for(auto& id:State(c)->bound)id=0;RefreshContext(c);}
MH_STATUS Add(void* address,void* replacement,std::vector<void*>& added){
    std::lock_guard lock(hookLock);if(originals.contains(address))return MH_OK;void* trampoline{};auto result=MH_CreateHook(address,replacement,&trampoline);if(result==MH_OK){originals[address]=trampoline;added.push_back(address);}return result;
}
// D3D11 may route a synchronized wrapper into an already-hooked implementation.
// The context's current vtable can therefore differ from the intercepted target.
// Each target gets a distinct typed thunk holding its own original trampoline.
template<class Function,auto Callback>struct Binding;
template<class Result,auto Callback,class... Args>
struct Binding<Result(STDMETHODCALLTYPE*)(Args...),Callback>{
    using Function=Result(STDMETHODCALLTYPE*)(Args...);
    static constexpr size_t Capacity=16;
    inline static std::array<std::atomic<Function>,Capacity> trampolines{};
    inline static size_t count{};
    template<size_t Index>static Result STDMETHODCALLTYPE Invoke(Args... args){return Callback(trampolines[Index].load(std::memory_order_acquire),args...);}
    template<size_t... Index>static auto Thunks(std::index_sequence<Index...>){return std::array<void*,sizeof...(Index)>{(void*)&Invoke<Index>...};}
    inline static const auto thunks=Thunks(std::make_index_sequence<Capacity>{});
};
template<class Function,auto Callback>MH_STATUS AddBound(void* address,std::vector<void*>& added){
    std::lock_guard lock(hookLock);if(originals.contains(address))return MH_OK;
    using Bank=Binding<Function,Callback>;if(Bank::count>=Bank::Capacity)return MH_ERROR_MEMORY_ALLOC;
    auto index=Bank::count;void* trampoline{};auto result=MH_CreateHook(address,Bank::thunks[index],&trampoline);
    if(result==MH_OK){Bank::trampolines[index].store((Function)trampoline,std::memory_order_release);++Bank::count;originals[address]=trampoline;added.push_back(address);}
    return result;
}
MH_STATUS AddCreation(ID3D11Device* owner,std::vector<void*>& added){
    auto table=*(void***)owner;MH_STATUS result=MH_OK;
    MH_STATUS(*bind[])(void*,std::vector<void*>&)={AddBound<CreateFn,Create<VS>>,AddBound<CreateFn,Create<PS>>,AddBound<CreateFn,Create<CS>>,AddBound<CreateFn,Create<GS>>,AddBound<CreateFn,Create<HS>>,AddBound<CreateFn,Create<DS>>};
    for(unsigned i=0;i<StageCount&&result==MH_OK;++i)result=bind[i](table[CreateSlots[i]],added);
    if(result==MH_OK)result=AddBound<SOFn,CreateSO>(table[14],added);return result;
}
MH_STATUS CaptureCreation(ID3D11Device* owner){
    std::vector<void*> added;auto result=AddCreation(owner,added);
    if(result==MH_OK)for(auto address:added){result=MH_EnableHook(address);if(result!=MH_OK)break;}
    if(result!=MH_OK){++shared->creationFailures;for(auto address:added){MH_DisableHook(address);MH_RemoveHook(address);std::lock_guard lock(hookLock);originals.erase(address);}}
    else ++shared->earlyDevices;
    return result;
}
decltype(&D3D11CreateDevice) createDeviceApi{};
decltype(&D3D11CreateDeviceAndSwapChain) createSwapApi{};
HRESULT WINAPI CreateDeviceApi(IDXGIAdapter* adapter,D3D_DRIVER_TYPE type,HMODULE software,UINT flags,const D3D_FEATURE_LEVEL* levels,UINT count,UINT sdk,ID3D11Device** owner,D3D_FEATURE_LEVEL* chosen,ID3D11DeviceContext** context){
    auto result=createDeviceApi(adapter,type,software,flags,levels,count,sdk,owner,chosen,context);
    if(SUCCEEDED(result)&&owner&&*owner)CaptureCreation(*owner);return result;
}
HRESULT WINAPI CreateSwapApi(IDXGIAdapter* adapter,D3D_DRIVER_TYPE type,HMODULE software,UINT flags,const D3D_FEATURE_LEVEL* levels,UINT count,UINT sdk,const DXGI_SWAP_CHAIN_DESC* description,IDXGISwapChain** swap,ID3D11Device** owner,D3D_FEATURE_LEVEL* chosen,ID3D11DeviceContext** context){
    auto result=createSwapApi(adapter,type,software,flags,levels,count,sdk,description,swap,owner,chosen,context);
    if(SUCCEEDED(result)&&owner&&*owner)CaptureCreation(*owner);return result;
}
MH_STATUS CaptureStartup(){
    auto module=LoadLibraryW(L"d3d11.dll");if(!module)return MH_ERROR_MODULE_NOT_FOUND;
    auto first=(void*)GetProcAddress(module,"D3D11CreateDevice"),second=(void*)GetProcAddress(module,"D3D11CreateDeviceAndSwapChain");
    if(!first||!second)return MH_ERROR_FUNCTION_NOT_FOUND;
    std::vector<void*> added;auto result=Add(first,(void*)CreateDeviceApi,added);
    if(result==MH_OK)result=Add(second,(void*)CreateSwapApi,added);
    if(result==MH_OK){std::lock_guard lock(hookLock);createDeviceApi=(decltype(createDeviceApi))originals.at(first);createSwapApi=(decltype(createSwapApi))originals.at(second);}
    if(result==MH_OK)for(auto address:added){result=MH_EnableHook(address);if(result!=MH_OK)break;}
    if(result!=MH_OK)for(auto address:added){MH_DisableHook(address);MH_RemoveHook(address);std::lock_guard lock(hookLock);originals.erase(address);}
    return result;
}
MH_STATUS AddContext(ID3D11DeviceContext* context,std::vector<void*>& added){
    auto cv=*(void***)context;MH_STATUS result=MH_OK;
    MH_STATUS(*sets[])(void*,std::vector<void*>&)={AddBound<SetFn,Set<VS>>,AddBound<SetFn,Set<PS>>,AddBound<SetFn,Set<CS>>,AddBound<SetFn,Set<GS>>,AddBound<SetFn,Set<HS>>,AddBound<SetFn,Set<DS>>};
    for(unsigned i=0;i<StageCount&&result==MH_OK;++i)result=sets[i](cv[SetSlots[i]],added);
        auto add=[&]<class Function,auto Callback>(unsigned slot){if(result==MH_OK)result=AddBound<Function,Callback>(cv[slot],added);};
        add.operator()<IndexedFn,Indexed>(12);add.operator()<DrawFn,Draw>(13);add.operator()<IndexedInstancedFn,IndexedInstanced>(20);add.operator()<InstancedFn,Instanced>(21);add.operator()<TopologyFn,Topology>(24);
        add.operator()<AutoFn,Auto>(38);add.operator()<IndirectFn,IndexedIndirect>(39);add.operator()<IndirectFn,Indirect>(40);add.operator()<DispatchFn,Dispatch>(41);add.operator()<IndirectFn,DispatchIndirect>(42);
    add.operator()<ExecuteFn,Execute>(58);add.operator()<AutoFn,Clear>(110);add.operator()<FinishFn,Finish>(114);
    return result;
}
MH_STATUS EnableAdded(MH_STATUS result,const std::vector<void*>& added){
    if(result==MH_OK)for(auto address:added){result=MH_EnableHook(address);if(result!=MH_OK)break;}
    if(result!=MH_OK)for(auto address:added){MH_DisableHook(address);MH_RemoveHook(address);std::lock_guard lock(hookLock);originals.erase(address);}return result;
}
void RefreshContext(ID3D11DeviceContext* context){
    if(internal)return;auto state=State(context);if(!state->ours)return;
    auto table=*(void***)context;std::array<void*,std::size(ContextSlots)> targets{};bool changed{};
    for(size_t i=0;i<targets.size();++i){targets[i]=table[ContextSlots[i]];bool known{};for(auto& value:state->knownMethods[i])if(value.load(std::memory_order_relaxed)==targets[i]){known=true;break;}changed|=!known;}
    if(!changed)return;
    std::lock_guard install(contextInstallLock);std::vector<void*> added;
    auto result=EnableAdded(AddContext(context,added),added);
    if(result==MH_OK){++contextRefreshes;for(size_t i=0;i<targets.size();++i){bool known{};for(auto& value:state->knownMethods[i])if(value.load(std::memory_order_relaxed)==targets[i]){known=true;break;}if(!known)for(auto& value:state->knownMethods[i])if(!value.load(std::memory_order_relaxed)){value.store(targets[i],std::memory_order_relaxed);break;}}}
    else ++contextRefreshFailures;
}
using ProtectFn=BOOL(STDMETHODCALLTYPE*)(ID3D11Multithread*,BOOL);
BOOL Protect(ProtectFn original,ID3D11Multithread* synchronization,BOOL enabled){
    auto previous=original(synchronization,enabled);
    ComPtr<ID3D11DeviceContext> context;ComPtr<ID3D11Device> owner;
    if(SUCCEEDED(synchronization->QueryInterface(IID_PPV_ARGS(&context))))context->GetDevice(&owner);
    if(context&&owner.Get()==device.Get()){
        RefreshContext(context.Get());
    }
    return previous;
}
MH_STATUS InstallDevice(){
    std::lock_guard install(contextInstallLock);
    ComPtr<ID3D11DeviceContext> deferred;if(FAILED(device->CreateDeferredContext(0,&deferred)))return MH_ERROR_UNSUPPORTED_FUNCTION;
    std::vector<void*> added;auto result=AddCreation(device.Get(),added);
    if(result==MH_OK)result=AddContext(immediate.Get(),added);
    if(result==MH_OK)result=AddContext(deferred.Get(),added);
    ComPtr<ID3D11Multithread> synchronization;
    if(result==MH_OK&&SUCCEEDED(immediate.As(&synchronization)))result=AddBound<ProtectFn,Protect>((*(void***)synchronization.Get())[5],added);
    return EnableAdded(result,added);
}
// Copy catalog data while protected; formatting, file I/O and disassembly must
// never hold the catalog mutex used by shader creation/binding/draw checks.
struct DumpEntry {
    uint32_t id{},stage{};uint64_t pointer{},hash{};uint32_t byteSize{},hasBytecode{},disabled{},saved{};
    uint64_t binds{},uses{},skipped{};
};
void PrintEntry(FILE* out,const DumpEntry& e){fprintf(out,"{\"id\":%u,\"stage\":\"%s\",\"pointer\":\"%llx\",\"hash\":\"%016llx\",\"identityKind\":\"%s\",\"byteSize\":%u,\"bytecodeAvailable\":%u,\"disabled\":%u,\"saved\":%u,\"binds\":%llu,\"uses\":%llu,\"skipped\":%llu}",e.id,StageName(e.stage),e.pointer,e.hash,e.hash?"bytecode":"session-object",e.byteSize,e.hasBytecode,e.disabled,e.saved,e.binds,e.uses,e.skipped);}
void Snapshot(uint32_t flag){
    auto n=std::min(shared->count.load(std::memory_order_acquire),Capacity);
    std::vector<DumpEntry> entries(n);std::vector<unsigned char> bytes;
    {
        std::lock_guard lock(tableLock);
        for(uint32_t i=0;i<n;++i){auto& e=shared->entries[i];entries[i]={e.id,e.stage,e.pointer,e.hash,e.byteSize,e.hasBytecode,e.disabled.load(),e.saved.load(),e.binds.load(),e.uses.load(),e.skipped.load()};}
        if(flag&&flag<=n)bytes=codes[flag-1];
    }
#ifdef SYBERIA_HUNTER_SELFTEST
    ++catalogDumps;
    if(pauseSnapshotIO.load()){SetEvent(snapshotIOEntered);WaitForSingleObject(snapshotIOContinue,3000);}
#endif
    auto file=flag?L"flag-"+std::to_wstring(shared->flagsSaved.load()+1)+L"-shader-"+std::to_wstring(flag)+L".json":L"shaders.json";auto path=directory/file;auto temp=path;temp+=L".tmp";FILE* out{};_wfopen_s(&out,temp.c_str(),L"w");if(!out)return;
    fprintf(out,"{\"gamePid\":%lu,\"flaggedId\":%u,\"startedTick\":%llu,\"tick\":%llu,\"earlyDevices\":%u,\"creationFailures\":%u,\"entries\":[\n",GetCurrentProcessId(),flag,shared->startedTick,GetTickCount64(),shared->earlyDevices.load(),shared->creationFailures.load());for(uint32_t i=0;i<n;++i){if(i)fputs(",\n",out);PrintEntry(out,entries[i]);}fputs("\n]}\n",out);fclose(out);MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING);
    if(flag&&flag<=n){auto& e=entries[flag-1];if(!bytes.empty()){char name[100]{};sprintf_s(name,"shader-%u-%s-%016llx",flag,StageName(e.stage),e.hash);FILE* blob{};_wfopen_s(&blob,(directory/(std::string(name)+".dxbc")).c_str(),L"wb");if(blob){fwrite(bytes.data(),1,bytes.size(),blob);fclose(blob);}ComPtr<ID3DBlob> assembly;if(SUCCEEDED(D3DDisassemble(bytes.data(),bytes.size(),0,nullptr,&assembly))){FILE* assemblyFile{};_wfopen_s(&assemblyFile,(directory/(std::string(name)+".asm")).c_str(),L"wb");if(assemblyFile){fwrite(assembly->GetBufferPointer(),1,assembly->GetBufferSize(),assemblyFile);fclose(assemblyFile);}}}++shared->flagsSaved;}
}
void PeriodicSnapshot(uint64_t tick){if(tick<shared->leaseUntil.load())Snapshot(0);}
HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* swap,UINT sync,UINT flags){
    if(flags&DXGI_PRESENT_TEST)return present(swap,sync,flags);DXGI_SWAP_CHAIN_DESC desc{};DWORD pid{};if(FAILED(swap->GetDesc(&desc)))return present(swap,sync,flags);GetWindowThreadProcessId(desc.OutputWindow,&pid);wchar_t cls[128]{};GetClassNameW(desc.OutputWindow,cls,128);if(pid!=GetCurrentProcessId()||wcscmp(cls,L"UnityWndClass"))return present(swap,sync,flags);
    if(!installed){if(FAILED(swap->GetDevice(IID_PPV_ARGS(&device))))return present(swap,sync,flags);device->GetImmediateContext(&immediate);auto result=InstallDevice();installed=result==MH_OK;shared->activation=installed?1:2;if(!installed)return present(swap,sync,flags);}
    // Unity reaches Present after the native pair. Freeze changes here for the
    // next complete frame, so controller input cannot split the eye decisions.
    RefreshContext(immediate.Get());SnapshotPolicy();bool previous=internal;internal=true;auto result=present(swap,sync,flags);internal=previous;return result;
}
DWORD WINAPI Worker(void*){
    wchar_t own[32768]{},exe[32768]{};GetModuleFileNameW(self,own,_countof(own));GetModuleFileNameW(nullptr,exe,_countof(exe));if(!syberia::Supported(exe))return 1;auto root=std::filesystem::path(own).parent_path();directory=root/(L"SyberiaShaderHunter-"+std::to_wstring(GetCurrentProcessId()));std::filesystem::create_directories(directory);auto log=_wfsopen((directory/L"hunter.log").c_str(),L"w",_SH_DENYNO);if(!log)return 2;
    mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Shared),(L"Local\\SyberiaVR.ShaderHunter."+std::to_wstring(GetCurrentProcessId())).c_str());if(!mapping||GetLastError()==ERROR_ALREADY_EXISTS)return 3;shared=(Shared*)MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Shared));if(!shared)return 4;new(shared) Shared{};shared->magic=Magic;shared->version=Version;shared->gamePid=GetCurrentProcessId();shared->capacity=Capacity;shared->startedTick=GetTickCount64();
    blocklistPath=root/L"ShaderBlocklist.txt";std::string profileError;if(!ReloadBlocklist(profileError))fprintf(log,"%s\n",profileError.c_str());
    std::ifstream probe(root/L"SyberiaShaderHunter.present");uintptr_t rva{};uint32_t stamp{},size{};probe>>std::hex>>rva>>stamp>>size;auto dxgi=(char*)LoadLibraryW(L"dxgi.dll");if(!probe||!dxgi)return 5;auto nt=(IMAGE_NT_HEADERS*)(dxgi+((IMAGE_DOS_HEADER*)dxgi)->e_lfanew);if(stamp!=nt->FileHeader.TimeDateStamp||size!=nt->OptionalHeader.SizeOfImage||rva>=size)return 6;
    auto init=MH_Initialize();auto created=init==MH_OK?MH_CreateHook(dxgi+rva,(void*)Present,(void**)&present):init;auto enabled=created==MH_OK?MH_EnableHook(dxgi+rva):created;fprintf(log,"presentHook=%d/%d; all six stages, immediate/deferred, native direct/indirect draws and dispatches; default pass-through\n",created,enabled);fflush(log);if(enabled!=MH_OK)return 7;
    auto early=OpenEventW(EVENT_MODIFY_STATE,FALSE,(L"Local\\SyberiaVR.ShaderHunter.Early."+std::to_wstring(GetCurrentProcessId())).c_str());
    if(early){auto result=CaptureStartup();fprintf(log,"startup device-creation capture=%d; main thread still suspended\n",result);fflush(log);if(result==MH_OK)SetEvent(early);CloseHandle(early);}
    uint64_t last{},profileTick{};for(;;){Sleep(100);auto flag=shared->flagRequest.exchange(0);if(flag)Snapshot(flag);auto tick=GetTickCount64();if(tick-profileTick>=1000){profileTick=tick;std::string error;if(!ReloadBlocklist(error)&&error!=profileError){fprintf(log,"%s; keeping previous profile\n",error.c_str());fflush(log);}profileError=error;}
        if(tick-last>=5000){last=tick;PeriodicSnapshot(tick);fprintf(log,"tick=%llu activation=%u shaders=%u disabled=%u lease=%d draws=%llu dispatches=%llu skipDraws=%llu skipDispatches=%llu overflow=%u flags=%u earlyDevices=%u creationFailures=%u contextRefreshes=%u contextRefreshFailures=%u\n",last,shared->activation.load(),shared->count.load(),shared->disabledCount.load(),int(last<shared->leaseUntil.load()),shared->draws.load(),shared->dispatches.load(),shared->skippedDraws.load(),shared->skippedDispatches.load(),shared->overflow.load(),shared->flagsSaved.load(),shared->earlyDevices.load(),shared->creationFailures.load(),contextRefreshes.load(),contextRefreshFailures.load());fflush(log);}}
}
}
#ifndef SYBERIA_HUNTER_SELFTEST
BOOL WINAPI DllMain(HMODULE module,DWORD reason,LPVOID){if(reason==DLL_PROCESS_ATTACH){self=module;DisableThreadLibraryCalls(module);if(auto thread=CreateThread(nullptr,0,Worker,nullptr,0,nullptr))CloseHandle(thread);}return TRUE;}
#else
int main(int argc,char** argv){
    auto check=[](bool good,const char* label){if(!good){fprintf(stderr,"FAIL %s\n",label);ExitProcess(1);}};auto good=[&](HRESULT result,const char* label){check(SUCCEEDED(result),label);};
    auto driver=argc>1&&!strcmp(argv[1],"--hardware")?D3D_DRIVER_TYPE_HARDWARE:D3D_DRIVER_TYPE_WARP;printf("GPU fixture driver=%s\n",driver==D3D_DRIVER_TYPE_HARDWARE?"hardware":"WARP");
    shared=new Shared{};shared->gamePid=GetCurrentProcessId();shared->magic=Magic;shared->version=Version;shared->startedTick=GetTickCount64();D3D_FEATURE_LEVEL level{};good(D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&immediate),"fixture device");
    const char* source="float4 VSMain(uint id:SV_VertexID):SV_Position{float2 p[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};return float4(p[id],0,1);} float4 PSMain():SV_Target{return float4(1,0,0,1);} float4 EarlyMain():SV_Target{return float4(0,1,0,1);} RWStructuredBuffer<uint> outputData:register(u0);[numthreads(1,1,1)]void CSMain(){outputData[0]=7;}";
    auto compile=[&](const char* entry,const char* target){ComPtr<ID3DBlob> code,error;good(D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,entry,target,0,0,&code,&error),entry);return code;};
    auto vb=compile("VSMain","vs_5_0"),pb=compile("PSMain","ps_5_0"),cb=compile("CSMain","cs_5_0"),eb=compile("EarlyMain","ps_5_0");ComPtr<ID3D11PixelShader> early;good(device->CreatePixelShader(eb->GetBufferPointer(),eb->GetBufferSize(),nullptr,&early),"pre-hook shader");
    check(MH_Initialize()==MH_OK,"MinHook");check(CaptureStartup()==MH_OK,"device-creation API capture before Unity device");
    auto originalDevice=device;device.Reset();ComPtr<ID3D11Device> startupDevice;ComPtr<ID3D11DeviceContext> startupContext;
    good(D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&startupDevice,nullptr,&startupContext),"startup device through intercepted API");
    ComPtr<ID3D11PixelShader> startupPS;ComPtr<ID3D11ComputeShader> startupCS;
    good(startupDevice->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&startupPS),"first startup PS");good(startupDevice->CreateComputeShader(cb->GetBufferPointer(),cb->GetBufferSize(),nullptr,&startupCS),"first startup CS");
    auto startupPSId=Identify(PS,startupPS.Get()),startupCSId=Identify(CS,startupCS.Get());check(shared->earlyDevices.load()>0&&shared->creationFailures.load()==0&&shared->entries[startupPSId-1].hash&&shared->entries[startupCSId-1].hash,"bytecode captured before first Present or bridge device selection");device=originalDevice;
    check(InstallDevice()==MH_OK,"immediate/deferred all-stage hooks");ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11ComputeShader> cs;good(device->CreateVertexShader(vb->GetBufferPointer(),vb->GetBufferSize(),nullptr,&vs),"VS");good(device->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&ps),"PS");good(device->CreateComputeShader(cb->GetBufferPointer(),cb->GetBufferSize(),nullptr,&cs),"CS");
    auto psid=Identify(PS,ps.Get()),csid=Identify(CS,cs.Get()),earlyid=Identify(PS,early.Get());check(shared->entries[psid-1].hasBytecode&&shared->entries[csid-1].hasBytecode&&!shared->entries[earlyid-1].hash,"bytecode and explicit session identities");
    D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=4;td.MipLevels=td.ArraySize=1;td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;ComPtr<ID3D11Texture2D> target,read;good(device->CreateTexture2D(&td,nullptr,&target),"target");td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;good(device->CreateTexture2D(&td,nullptr,&read),"readback");ComPtr<ID3D11RenderTargetView> rtv;good(device->CreateRenderTargetView(target.Get(),nullptr,&rtv),"RTV");
    D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;ComPtr<ID3D11RasterizerState> raster;good(device->CreateRasterizerState(&rd,&raster),"raster");ComPtr<ID3D11DeviceContext> deferred;good(device->CreateDeferredContext(0,&deferred),"deferred context");
    auto setup=[&](ID3D11DeviceContext* c){auto view=rtv.Get();c->OMSetRenderTargets(1,&view,nullptr);c->RSSetState(raster.Get());D3D11_VIEWPORT vp{0,0,4,4,0,1};c->RSSetViewports(1,&vp);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);};
    auto pixel=[&](bool useDeferred){const float black[4]{};immediate->ClearRenderTargetView(rtv.Get(),black);auto c=useDeferred?deferred.Get():immediate.Get();setup(c);c->Draw(3,0);if(useDeferred){ComPtr<ID3D11CommandList> list;good(c->FinishCommandList(FALSE,&list),"finish list");immediate->ExecuteCommandList(list.Get(),FALSE);}immediate->CopyResource(read.Get(),target.Get());D3D11_MAPPED_SUBRESOURCE map{};good(immediate->Map(read.Get(),0,D3D11_MAP_READ,0,&map),"map pixel");auto color=*(const uint32_t*)map.pData;immediate->Unmap(read.Get(),0);return color;};
    shared->leaseUntil=GetTickCount64()+60000;SnapshotPolicy();check(pixel(false)==0xff0000ff&&pixel(true)==0xff0000ff,"original immediate and deferred draws");shared->entries[psid-1].disabled=1;shared->disabledCount=1;SnapshotPolicy();check(pixel(false)==0&&pixel(true)==0,"PS suppression both context classes");shared->entries[psid-1].disabled=0;check(pixel(false)==0,"policy frozen until frame boundary");SnapshotPolicy();check(pixel(false)==0xff0000ff&&pixel(true)==0xff0000ff,"restored draw");
    shared->entries[psid-1].disabled=1;SnapshotPolicy();shared->leaseUntil=0;check(pixel(false)==0,"lease cannot split frame");SnapshotPolicy();check(pixel(false)==0xff0000ff,"lease fail-open at frame boundary");shared->entries[psid-1].disabled=0;
    D3D11_BUFFER_DESC bd{};bd.ByteWidth=4;bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;bd.StructureByteStride=4;ComPtr<ID3D11Buffer> data,readData;good(device->CreateBuffer(&bd,nullptr,&data),"compute buffer");bd.BindFlags=bd.MiscFlags=bd.StructureByteStride=0;bd.Usage=D3D11_USAGE_STAGING;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;good(device->CreateBuffer(&bd,nullptr,&readData),"compute staging");ComPtr<ID3D11UnorderedAccessView> uav;good(device->CreateUnorderedAccessView(data.Get(),nullptr,&uav),"compute UAV");
    auto compute=[&](bool useDeferred){const UINT zero[4]{};immediate->ClearUnorderedAccessViewUint(uav.Get(),zero);auto c=useDeferred?deferred.Get():immediate.Get();auto view=uav.Get();c->CSSetUnorderedAccessViews(0,1,&view,nullptr);c->CSSetShader(cs.Get(),nullptr,0);c->Dispatch(1,1,1);if(useDeferred){ComPtr<ID3D11CommandList> list;good(c->FinishCommandList(FALSE,&list),"compute finish");immediate->ExecuteCommandList(list.Get(),FALSE);}immediate->CopyResource(readData.Get(),data.Get());D3D11_MAPPED_SUBRESOURCE map{};good(immediate->Map(readData.Get(),0,D3D11_MAP_READ,0,&map),"compute map");auto value=*(const uint32_t*)map.pData;immediate->Unmap(readData.Get(),0);return value;};
    shared->leaseUntil=GetTickCount64()+60000;SnapshotPolicy();check(compute(false)==7&&compute(true)==7,"original compute both contexts");shared->entries[csid-1].disabled=1;SnapshotPolicy();check(compute(false)==0&&compute(true)==0,"CS suppression both contexts");shared->entries[csid-1].disabled=0;SnapshotPolicy();check(compute(false)==7&&compute(true)==7,"compute restore");
    ComPtr<ID3D11Multithread> multithread;good(immediate.As(&multithread),"multithread context interface");
    printf("Checking hooked contexts across D3D11 multithread protection changes\n");fflush(stdout);
    for(BOOL enabled:{TRUE,FALSE,TRUE}){multithread->SetMultithreadProtected(enabled);check(pixel(false)==0xff0000ff&&pixel(true)==0xff0000ff&&compute(false)==7&&compute(true)==7,"native rendering after context synchronization switch");shared->entries[psid-1].disabled=1;shared->entries[csid-1].disabled=1;SnapshotPolicy();check(pixel(false)==0&&pixel(true)==0&&compute(false)==0&&compute(true)==0,"graphics and compute filtering after synchronization switch");shared->entries[psid-1].disabled=0;shared->entries[csid-1].disabled=0;SnapshotPolicy();}
    auto fixture=std::filesystem::path("research/shader-hunter-fixture-v2");directory=fixture/(L"SyberiaShaderHunter-"+std::to_wstring(GetCurrentProcessId()));std::filesystem::create_directories(directory);blocklistPath=fixture/L"ShaderBlocklist.txt";std::string error;
    check(WriteBlocklist(blocklistPath,{},error),"empty fixture profile");Snapshot(psid);Snapshot(csid);check(shared->flagsSaved==2,"PS and CS flags and bytecode dumps");
    size_t added{};check(SaveFlagged(fixture,shared,added,error)&&added==2,"persist exact flagged bytecode identities");check(ReloadBlocklist(error),"load persistent profile");shared->leaseUntil=0;SnapshotPolicy();
    auto savedImmediatePixel=pixel(false),savedDeferredPixel=pixel(true),savedImmediateCompute=compute(false),savedDeferredCompute=compute(true);
    printf("saved filter results pixel=%08x/%08x compute=%u/%u contextRefresh=%u failures=%u mask=%u skipped=%llu/%llu\n",savedImmediatePixel,savedDeferredPixel,savedImmediateCompute,savedDeferredCompute,contextRefreshes.load(),contextRefreshFailures.load(),policy.load()->stageMask,shared->skippedDraws.load(),shared->skippedDispatches.load());fflush(stdout);
    check(savedImmediatePixel==0&&savedDeferredPixel==0&&savedImmediateCompute==0&&savedDeferredCompute==0,"saved PS and CS apply without controller lease on both context classes");
    // Repeated draws still query actual immediate-context state, while known
    // shader identities and unchanged no-panel frame policies avoid locks/work.
    Identify(PS,ps.Get());auto lookupsBefore=identityLookups.load(),hitsBefore=identityHits.load();
    for(unsigned repeat=0;repeat<1000;++repeat)check(Identify(PS,ps.Get())==psid,"stable shader identity cache");
    check(identityLookups.load()==lookupsBefore&&identityHits.load()==hitsBefore+1000,"one thousand repeated shader identities avoid catalog lock/lookups");
    Identify(PS,ps.Get(),pb->GetBufferPointer(),pb->GetBufferSize());check(identityLookups.load()==lookupsBefore+1,"bytecode inputs always use creation/capture path");
    auto stablePolicy=policy.load();auto buildsBefore=policyBuilds.load();
    for(unsigned repeat=0;repeat<1000;++repeat)SnapshotPolicy();
    check(policy.load()==stablePolicy&&policyBuilds.load()==buildsBefore,"one thousand unchanged filter frames reuse immutable policy");
    auto topologyBefore=topologyQueries.load();check(pixel(false)==0&&pixel(true)==0&&compute(false)==0,"cached policy retains exact saved filtering");
    check(topologyQueries.load()==topologyBefore,"pixel/compute-only saved profile avoids topology queries");
    const char* blueSource="float4 main():SV_Target{return float4(0,0,1,1);}";
    ComPtr<ID3DBlob> blueBytes,blueError;good(D3DCompile(blueSource,strlen(blueSource),nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&blueBytes,&blueError),"new shader after cached policy");
    ComPtr<ID3D11PixelShader> blue;good(device->CreatePixelShader(blueBytes->GetBufferPointer(),blueBytes->GetBufferSize(),nullptr,&blue),"new catalog shader");
    check(shared->count.load()>stablePolicy->disabled.size(),"new shader expands catalog");SnapshotPolicy();
    check(policy.load()!=stablePolicy&&policy.load()->disabled.size()==shared->count.load(),"catalog growth invalidates cached policy");
    auto red=ps;ps=blue;check(pixel(false)==0xffff0000&&pixel(true)==0xffff0000,"new unrelated shader renders on both context types");ps=red;check(pixel(false)==0,"saved shader suppression survives identity changes");
    printf("Fast-path checks: 1000 identity hits without catalog lookups, 1000 policy reuses without rebuilds; topology queries avoided; catalog growth invalidated policy\n");fflush(stdout);
    auto dumpsBefore=catalogDumps.load();PeriodicSnapshot(GetTickCount64());check(catalogDumps.load()==dumpsBefore,"closed panel produces no automatic catalog dump");
    snapshotIOEntered=CreateEventW(nullptr,TRUE,FALSE,nullptr);snapshotIOContinue=CreateEventW(nullptr,TRUE,FALSE,nullptr);check(snapshotIOEntered&&snapshotIOContinue,"snapshot concurrency fixture events");
    pauseSnapshotIO=true;std::thread dump([]{Snapshot(0);});check(WaitForSingleObject(snapshotIOEntered,1000)==WAIT_OBJECT_0,"catalog dump reached unlocked I/O phase");
    check(tableLock.try_lock(),"catalog mutex is free during stalled snapshot I/O");tableLock.unlock();
    auto ioStarted=GetTickCount64();ComPtr<ID3D11PixelShader> duringDump;good(device->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&duringDump),"shader creation while snapshot I/O is stalled");
    check(Identify(PS,duringDump.Get())!=0&&GetTickCount64()-ioStarted<500,"catalog identity creation proceeds independently of stalled file I/O");
    check(pixel(false)==0&&pixel(true)==0&&compute(false)==0&&compute(true)==0,"render and compute filtering continue while dump I/O is stalled");
    check(WaitForSingleObject(snapshotIOContinue,0)==WAIT_TIMEOUT,"I/O fixture is still blocked while rendering completed");
    SetEvent(snapshotIOContinue);dump.join();pauseSnapshotIO=false;CloseHandle(snapshotIOEntered);CloseHandle(snapshotIOContinue);
    shared->leaseUntil=GetTickCount64()+60000;dumpsBefore=catalogDumps.load();PeriodicSnapshot(GetTickCount64());check(catalogDumps.load()==dumpsBefore+1,"open panel retains periodic snapshot support");shared->leaseUntil=0;
    puts("Snapshot checks: no idle dumps; catalog lookup, shader creation and immediate/deferred draw/dispatch progress while snapshot I/O is stalled.");
    ComPtr<ID3D11PixelShader> recreated;good(device->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&recreated),"recreated same bytecode");auto recreatedId=Identify(PS,recreated.Get());check(shared->entries[recreatedId-1].saved.load()==1,"profile recognizes a newly created shader object by bytecode");
    shared->leaseUntil=GetTickCount64()+60000;for(uint32_t i=0;i<shared->count;++i)shared->entries[i].disabled=0;SnapshotPolicy();check(pixel(false)==0xff0000ff&&compute(false)==7,"controller can temporarily restore saved shaders");shared->leaseUntil=0;check(pixel(false)==0xff0000ff,"closing panel does not change half a frame");SnapshotPolicy();check(pixel(false)==0&&compute(false)==0,"saved profile resumes at frame boundary after controller close");
    {std::ofstream broken(blocklistPath);broken<<"PS 0000000000000000 10\n";}check(!ReloadBlocklist(error),"reject invalid zero-hash profile");SnapshotPolicy();check(pixel(false)==0&&compute(false)==0,"invalid file preserves previous effective profile");check(WriteBlocklist(blocklistPath,blocked,error),"restore valid fixture profile");
    Snapshot(earlyid);check(!SaveFlagged(fixture,shared,added,error),"refuse session-only flagged shader rather than saving unstable IDs");Blocklist retained;check(ReadBlocklist(blocklistPath,retained,error)&&retained==blocked,"failed save leaves valid profile intact");
    check(WriteBlocklist(blocklistPath,{},error)&&ReloadBlocklist(error),"remove saved filter");SnapshotPolicy();check(pixel(false)==0xff0000ff&&compute(false)==7,"profile removal restores native drawing and compute");
    check(MH_DisableHook(MH_ALL_HOOKS)==MH_OK,"remove hooks");printf("PASS startup creation capture before first Present; immediate/deferred drawing and compute; frozen frame policy; exact PS/CS profile persistence without controller; temporary restore; session-only rejection; flag/DXBC/disassembly\n");return 0;
}
#endif
