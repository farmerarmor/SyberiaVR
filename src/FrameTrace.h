#pragma once
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <type_traits>
#include <array>
#include <bit>
#include <string>
namespace frametrace {
constexpr uint32_t Magic=0x27545246,Version=5,Capacity=4096;
enum class HdrpPhase : size_t {
    Cull, Request, GraphRecord, GraphCompile, GraphExecute, UnitySubmit, DepthOfFieldHook, Count
};
struct HdrpPhaseTotal { int64_t ticks{}, calls{}; };
struct HdrpProfile {
    uint64_t bindingMask{}, threadCycles{};
    std::array<HdrpPhaseTotal, static_cast<size_t>(HdrpPhase::Count)> phases{};
};
struct Times {
    int64_t renderEntry{},controlsDone{},setupDone{},bodyDone{},nativeBegin{},nativeReturn{},scopeDone{},uiDone{},published{};
    HdrpProfile hdrp{};
    uint64_t hdrpGcTimeSliceNs{};
};
struct Sample {
    uint64_t pair{},unityFrame{},flags{};
    int64_t xrTime{},xrPeriod{},displayQpc{},beginQpc{},eventWaitTicks{},xrWaitTicks{},readyQpc{};
    uint64_t beforeWaitGcEnabled{},beforeWaitGcBudgetNs{};
    int64_t beforeWaitGcTicks{};
    uint64_t beforeWaitGcWork{};
    Times main{};
    int64_t graphicsMarker{},presentEnter{},acquireTicks{},copiesDone{},submitEnter{},submitReturn{},mirrorTicks{},desktopEnter{},desktopReturn{},frameDoneQpc{},tracePublishQpc{};
};
constexpr auto Columns=std::to_array<const char*>({
    "pair","unity_frame","flags","xr_time_ns","xr_period_ns","predicted_display_qpc",
    "begin_qpc","event_wait_ticks","xr_wait_ticks","wait_return_qpc",
    "before_wait_gc_enabled","before_wait_gc_budget_ns","before_wait_gc_ticks","before_wait_gc_work",
    "render_entry_qpc","controls_done_qpc",
    "setup_done_qpc","body_done_qpc","native_begin_qpc","native_return_qpc","scope_done_qpc","ui_done_qpc","publish_qpc",
    "hdrp_binding_mask","hdrp_thread_cycles",
    "hdrp_cull_ticks","hdrp_cull_calls",
    "hdrp_request_other_ticks","hdrp_request_other_calls",
    "hdrp_graph_record_ticks","hdrp_graph_record_calls",
    "hdrp_graph_compile_ticks","hdrp_graph_compile_calls",
    "hdrp_graph_execute_ticks","hdrp_graph_execute_calls",
    "hdrp_unity_submit_ticks","hdrp_unity_submit_calls",
    "hdrp_dof_hook_ticks","hdrp_dof_hook_calls",
    "hdrp_gc_time_slice_override_ns",
    "graphics_callback_qpc","present_enter_qpc","acquire_wait_ticks","copies_done_qpc","submit_enter_qpc",
    "submit_return_qpc","mirror_ticks","desktop_enter_qpc","desktop_return_qpc","frame_done_qpc","trace_publish_qpc"
});
static_assert(std::is_trivially_copyable_v<Sample> && sizeof(Sample)==Columns.size()*sizeof(int64_t));
struct alignas(8) Slot {std::atomic<uint32_t> owner{};uint32_t padding{};uint64_t sequence{};Sample sample{};};
template<size_t N=Capacity>struct Ring {
    uint32_t magic{Magic},version{Version},pid{},sampleBytes{sizeof(Sample)};
    uint64_t frequency{},qpcBase{},filetimeBase{};
    std::atomic<uint64_t> head{},skipped{};std::atomic<uint32_t> ready{};uint32_t reserved{};
    Slot slots[N]{};
};
using Shared=Ring<>;
static_assert(std::atomic<uint64_t>::is_always_lock_free&&std::atomic<uint32_t>::is_always_lock_free);
static_assert(offsetof(Shared,head)==40&&offsetof(Shared,slots)==64);
inline std::wstring Name(uint32_t pid){return L"Local\\SyberiaVR.FrameTrace."+std::to_wstring(pid);}
// One render-thread producer. The collector briefly claims a slot to copy it.
// The game never waits: a busy slot drops trace data, not a rendered frame.
template<size_t N>bool Write(Ring<N>& ring,const Sample& sample){
    auto sequence=ring.head.load(std::memory_order_relaxed)+1;auto& slot=ring.slots[(sequence-1)%N];uint32_t empty{};
    bool wrote=slot.owner.compare_exchange_strong(empty,2,std::memory_order_acquire,std::memory_order_relaxed);
    if(wrote){slot.sequence=sequence;slot.sample=sample;slot.owner.store(0,std::memory_order_release);}else ring.skipped.fetch_add(1,std::memory_order_relaxed);
    ring.head.store(sequence,std::memory_order_release);return wrote;
}
enum class ReadResult {Present,Missing,Busy};
template<size_t N>ReadResult Read(Ring<N>& ring,uint64_t sequence,Sample& sample){
    auto& slot=ring.slots[(sequence-1)%N];uint32_t empty{};
    if(!slot.owner.compare_exchange_strong(empty,1,std::memory_order_acquire,std::memory_order_relaxed))return ReadResult::Busy;
    bool matches=slot.sequence==sequence;if(matches)sample=slot.sample;slot.owner.store(0,std::memory_order_release);
    return matches?ReadResult::Present:ReadResult::Missing;
}
inline bool Compatible(const Shared* shared,uint32_t pid){return shared&&shared->ready.load(std::memory_order_acquire)==1&&shared->magic==Magic&&shared->version==Version&&shared->pid==pid&&shared->sampleBytes==sizeof(Sample)&&shared->frequency>0;}
}
