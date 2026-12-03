#include "GpuPassTrace.h"
#include "RenderGraphCommands.h"
#include <MinHook.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <utility>

namespace gpupasstrace {
namespace {
using Microsoft::WRL::ComPtr;
constexpr unsigned MaxPasses = 192;
constexpr unsigned PairInterval = 181;
constexpr unsigned IndexBits = 8;
constexpr unsigned IndexMask = (1u << IndexBits) - 1;
constexpr unsigned PairMask = (1u << (31 - IndexBits)) - 1;
static_assert(MaxPasses <= IndexMask + 1);

constexpr size_t GraphContextOffset = 0x58, PassNameOffset = 0x10, CameraOffset = 0x38;
constexpr size_t CulledOffset = 0x1c, AsyncOffset = 0x40;
constexpr auto GraphContextType = "UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraphContext";
constexpr auto PassType = "UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraphPass";

using ExecutePass = void(*)(void*, void*, int, void*);
ExecutePass originalPass{};
int (*stringLength)(void*){};
const wchar_t* (*stringChars)(void*){};
bool requestsReady{};
std::atomic<bool> deviceReady{};
std::atomic<uint64_t> queuedPair{}, publishedPair{};
thread_local bool recordPair{};
thread_local int requestEye{-1};
void* eyeCameras[2]{};

struct PassLabel {
    std::array<char, 64> name{};
    unsigned eye{};
};
struct CapturedPair {
    std::array<PassLabel, MaxPasses> labels;
    DeferredLighting lighting[2]{};
    unsigned count{}, eyes{}, asyncPasses{}, omitted{};
    int desktopCameras{};
} captured;

const char* LightingName(DeferredLighting mode) {
    switch (mode) {
    case DeferredLighting::Compute: return "compute";
    case DeferredLighting::Raster: return "raster";
    case DeferredLighting::Untiled: return "untiled";
    default: return "unknown";
    }
}

struct Range {
    ComPtr<ID3D11Query> begin, end;
    bool began{}, ended{};
};
struct PassTimes {
    std::array<double, MaxPasses> passes{};
    double render{}, transfer{};
    unsigned timed{};
};

// D3D state belongs exclusively to Unity's graphics thread. Main-thread
// labels are published after all command-buffer events have been recorded.
ID3D11DeviceContext* context{};
DWORD graphicsThread{};
std::array<Range, MaxPasses> ranges;
ComPtr<ID3D11Query> disjoint, renderDone, transferBegin, transferDone;
enum class State { Idle, Recording, Submitted };
State state{State::Idle};
bool rendered{}, transferring{}, keep{};
unsigned firstRange{};

bool OnGraphicsThread() {
    return deviceReady.load(std::memory_order_acquire) && GetCurrentThreadId() == graphicsThread;
}

bool CreateQueries(ID3D11Device* device) {
    const D3D11_QUERY_DESC interval{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    if (FAILED(device->CreateQuery(&interval, &disjoint)))
        return false;
    const D3D11_QUERY_DESC timestamp{D3D11_QUERY_TIMESTAMP, 0};
    for (auto query : {std::addressof(renderDone), std::addressof(transferBegin), std::addressof(transferDone)})
        if (FAILED(device->CreateQuery(&timestamp, query->ReleaseAndGetAddressOf())))
            return false;
    for (auto& range : ranges)
        if (FAILED(device->CreateQuery(&timestamp, &range.begin)) ||
            FAILED(device->CreateQuery(&timestamp, &range.end)))
            return false;
    return true;
}

void ResetCapture() {
    state = State::Idle;
    publishedPair.store(0, std::memory_order_relaxed);
    queuedPair.store(0, std::memory_order_release);
}

int EventId(uint64_t pair, unsigned index) {
    return static_cast<int>(((pair & PairMask) << IndexBits) | index);
}

bool DecodeEvent(int event, unsigned& index) {
    const auto pair = queuedPair.load(std::memory_order_acquire);
    const auto value = static_cast<unsigned>(event);
    index = value & IndexMask;
    return pair && (value >> IndexBits) == (pair & PairMask) && index < MaxPasses;
}

void __stdcall BeginPass(int event) {
    unsigned index{};
    if (!OnGraphicsThread() || !DecodeEvent(event, index) || state == State::Submitted)
        return;
    if (state == State::Idle) {
        for (auto& range : ranges)
            range.began = range.ended = false;
        rendered = transferring = keep = false;
        firstRange = index;
        context->Begin(disjoint.Get());
        state = State::Recording;
    }
    if (rendered || ranges[index].began)
        return;
    ranges[index].began = true;
    context->End(ranges[index].begin.Get());
}

void __stdcall EndPass(int event) {
    unsigned index{};
    if (!OnGraphicsThread() || state != State::Recording || rendered || !DecodeEvent(event, index))
        return;
    if (ranges[index].began && !ranges[index].ended) {
        ranges[index].ended = true;
        context->End(ranges[index].end.Get());
    }
}

bool CopyName(void* pass, PassLabel& label) {
    auto name = pass ? rendergraph::ReferenceAt(pass, PassNameOffset) : nullptr;
    const auto length = name ? stringLength(name) : 0;
    if (length <= 0)
        return false;
    const auto count = WideCharToMultiByte(CP_UTF8, 0, stringChars(name), std::min(length, 40),
        label.name.data(), static_cast<int>(label.name.size() - 1), nullptr, nullptr);
    if (!count)
        return false;
    label.name[count] = '\0';
    for (int i = 0; i < count; ++i)
        if (static_cast<unsigned char>(label.name[i]) < 32 || label.name[i] == '|')
            label.name[i] = ' ';
    return true;
}

void RenderPass(void* graph, void* info, int index, void* method) {
    if (!recordPair || requestEye < 0 || !info || !graph ||
        static_cast<const uint8_t*>(info)[CulledOffset]) {
        originalPass(graph, info, index, method);
        return;
    }
    if (static_cast<const uint8_t*>(info)[AsyncOffset]) {
        ++captured.asyncPasses;
        originalPass(graph, info, index, method);
        return;
    }

    auto graphContext = rendergraph::ReferenceAt(graph, GraphContextOffset);
    auto command = rendergraph::events.CommandBuffer(graphContext);
    if (!command || captured.count >= MaxPasses ||
        !CopyName(rendergraph::ReferenceAt(info, 0), captured.labels[captured.count])) {
        ++captured.omitted;
        originalPass(graph, info, index, method);
        return;
    }
    captured.labels[captured.count].eye = static_cast<unsigned>(requestEye);
    captured.eyes |= 1u << requestEye;
    const auto event = EventId(queuedPair.load(std::memory_order_relaxed), captured.count++);
    rendergraph::events.Enqueue(command, &BeginPass, event);
    originalPass(graph, info, index, method);
    // A synchronous pass can flush or clear the command buffer as it records.
    // Resolve the trailing marker from the context the pass returned with.
    if (auto tail = rendergraph::events.CommandBuffer(graphContext))
        rendergraph::events.Enqueue(tail, &EndPass, event);
}

bool ReadTimestamp(ID3D11Query* query, uint64_t& ticks) {
    return context->GetData(query, &ticks, sizeof(ticks), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
}

bool ReadTimes(uint64_t frequency, PassTimes& times) {
    uint64_t first{}, last{}, copyStart{}, copyEnd{};
    if (!ReadTimestamp(ranges[firstRange].begin.Get(), first) || !ReadTimestamp(renderDone.Get(), last) ||
        !ReadTimestamp(transferBegin.Get(), copyStart) || !ReadTimestamp(transferDone.Get(), copyEnd) ||
        last < first || copyStart < last || copyEnd < copyStart)
        return false;
    const double ms = 1000.0 / frequency;
    times.render = (last - first) * ms;
    times.transfer = (copyEnd - copyStart) * ms;
    times.passes.fill(-1.0);
    uint64_t previous = first;
    unsigned measuredEyes{};
    for (unsigned i = 0; i < captured.count; ++i) {
        const auto& range = ranges[i];
        uint64_t start{}, end{};
        if (!range.began || !range.ended || !ReadTimestamp(range.begin.Get(), start) ||
            !ReadTimestamp(range.end.Get(), end) || start < previous || end < start || end > last)
            continue;
        times.passes[i] = (end - start) * ms;
        ++times.timed;
        measuredEyes |= 1u << captured.labels[i].eye;
        previous = end;
    }
    return measuredEyes == 3;
}

void Report(uint64_t pair, const PassTimes& times) {
    struct Total {
        const char* name{};
        double eyes[2]{};
        double Sum() const { return eyes[0] + eyes[1]; }
    };
    std::array<Total, MaxPasses> totals{};
    unsigned count{};
    double measured[2]{};
    for (unsigned i = 0; i < captured.count; ++i) {
        if (times.passes[i] < 0)
            continue;
        const auto& label = captured.labels[i];
        const auto name = label.name.data();
        auto total = std::find_if(totals.begin(), totals.begin() + count,
            [name](const Total& value) { return std::strcmp(name, value.name) == 0; });
        if (total == totals.begin() + count) {
            total->name = name;
            ++count;
        }
        total->eyes[label.eye] += times.passes[i];
        measured[label.eye] += times.passes[i];
    }
    const auto top = std::min(count, 8u);
    std::partial_sort(totals.begin(), totals.begin() + top, totals.begin() + count,
        [](const Total& left, const Total& right) { return left.Sum() > right.Sum(); });
    char breakdown[1024]{};
    size_t used{};
    for (unsigned i = 0; i < top; ++i) {
        const auto& total = totals[i];
        const auto written = std::snprintf(breakdown + used, sizeof(breakdown) - used,
            " | %s=%.3f/%.3f", total.name, total.eyes[0], total.eyes[1]);
        if (written < 0 || static_cast<size_t>(written) >= sizeof(breakdown) - used)
            break;
        used += static_cast<size_t>(written);
    }
    Log("GPU pass sample pair=%llu desktop=%d spans=%u/%u async=%u omitted=%u renderMs=%.3f transferMs=%.3f leftMs=%.3f rightMs=%.3f lighting=%s/%s%s",
        pair, captured.desktopCameras, times.timed, captured.count, captured.asyncPasses, captured.omitted,
        times.render, times.transfer, measured[0], measured[1],
        LightingName(captured.lighting[0]), LightingName(captured.lighting[1]), breakdown);
}
}

bool Install(void* requestClass, void* hdCameraField) {
    auto graph = il::Class(rendergraph::Namespace, "RenderGraph");
    auto pass = il::Class(rendergraph::Namespace, "RenderGraphPass");
    void* compiled{};
    if (graph) {
        void* iterator{};
        while (auto nested = il::class_get_nested_types(graph, &iterator))
            if (!std::strcmp(il::class_get_name(nested), "CompiledPassInfo")) {
                compiled = nested;
                break;
            }
    }
    if (!rendergraph::events.Bind() ||
        !rendergraph::FieldAt(graph, "m_RenderGraphContext", GraphContextOffset, GraphContextType) ||
        !rendergraph::FieldAt(pass, "<name>k__BackingField", PassNameOffset, "System.String") ||
        !rendergraph::FieldAt(compiled, "pass", sizeof(il::Object), PassType) ||
        !rendergraph::FieldAt(compiled, "culled", CulledOffset + sizeof(il::Object), "System.Boolean") ||
        !rendergraph::FieldAt(compiled, "enableAsyncCompute", AsyncOffset + sizeof(il::Object), "System.Boolean") ||
        !rendergraph::FieldAt(requestClass, "hdCamera", sizeof(il::Object), "UnityEngine.Rendering.HighDefinition.HDCamera") ||
        !hdCameraField || il::field_get_offset(hdCameraField) != CameraOffset ||
        il::Type(il::field_get_type(hdCameraField)) != "UnityEngine.Camera")
        return false;

    auto method = il::Exact(graph, "ExecuteCompiledPass", {
        "UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraph.CompiledPassInfo&", "System.Int32"});
    auto target = il::Pointer(method);
    auto assembly = GetModuleHandleW(L"GameAssembly.dll");
    constexpr unsigned char entry[]{0x44, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10,
        0x48, 0x89, 0x4c, 0x24, 0x08, 0x53, 0x56, 0x57};
    if (!target || reinterpret_cast<uintptr_t>(target) != reinterpret_cast<uintptr_t>(assembly) + 0x1A42690 ||
        std::memcmp(target, entry, sizeof(entry)) || (il::method_get_flags(method, nullptr) & 0x10) ||
        il::Type(il::method_get_return_type(method)) != "System.Void")
        return false;
    stringLength = reinterpret_cast<decltype(stringLength)>(GetProcAddress(assembly, "il2cpp_string_length"));
    stringChars = reinterpret_cast<decltype(stringChars)>(GetProcAddress(assembly, "il2cpp_string_chars"));
    if (!stringLength || !stringChars)
        return false;
    const auto created = MH_CreateHook(target, &RenderPass, reinterpret_cast<void**>(&originalPass));
    const auto enabled = created == MH_OK ? MH_EnableHook(target) : created;
    if (created == MH_OK && enabled != MH_OK)
        MH_RemoveHook(target);
    Log("GPU pass trace ExecuteCompiledPass create=%d enable=%d", created, enabled);
    return enabled == MH_OK;
}

void EnableRequests(bool requestHookReady) { requestsReady = requestHookReady; }

void BindDevice(ID3D11Device* device, ID3D11DeviceContext* supplied) {
    if (!device || !supplied || supplied->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
        !CreateQueries(device)) {
        Log("GPU pass trace unavailable after D3D11 query allocation");
        return;
    }
    context = supplied;
    graphicsThread = GetCurrentThreadId();
    deviceReady.store(true, std::memory_order_release);
    Log("GPU pass trace ready interval=%u pairs capacity=%u passes (no-flush polling)", PairInterval, MaxPasses);
}

PairScope::PairScope(uint64_t pair, bool stereo, void* left, void* right, int desktopCameras) {
    if (!requestsReady || !stereo || !left || !right || !pair || pair % PairInterval ||
        !deviceReady.load(std::memory_order_acquire))
        return;
    uint64_t empty{};
    if (!queuedPair.compare_exchange_strong(empty, pair, std::memory_order_acq_rel))
        return;
    eyeCameras[0] = left;
    eyeCameras[1] = right;
    captured.count = captured.eyes = captured.asyncPasses = captured.omitted = 0;
    captured.lighting[0] = captured.lighting[1] = DeferredLighting::Unknown;
    captured.desktopCameras = desktopCameras;
    active = recordPair = true;
}

void PairScope::Publish() {
    if (!active)
        return;
    const auto pair = queuedPair.load(std::memory_order_relaxed);
    publishedPair.store(pair, std::memory_order_release);
    active = recordPair = false;
}

PairScope::~PairScope() { Publish(); }

RequestScope::RequestScope(void* request) : previous(std::exchange(requestEye, -1)) {
    if (!recordPair || !request)
        return;
    auto hdCamera = rendergraph::ReferenceAt(request, 0);
    auto camera = hdCamera ? rendergraph::ReferenceAt(hdCamera, CameraOffset) : nullptr;
    requestEye = camera == eyeCameras[0] ? 0 : camera == eyeCameras[1] ? 1 : -1;
}

RequestScope::~RequestScope() { requestEye = previous; }

void SetDeferredLighting(unsigned eye, DeferredLighting mode) {
    if (recordPair && eye < 2)
        captured.lighting[eye] = mode;
}

void MarkRendered(uint32_t pair) {
    const auto sampled = publishedPair.load(std::memory_order_acquire);
    if (!sampled || static_cast<uint32_t>(sampled) != pair ||
        !OnGraphicsThread() || state != State::Recording || rendered)
        return;
    context->End(renderDone.Get());
    rendered = true;
}

void BeginTransfer(uint64_t pair) {
    if (publishedPair.load(std::memory_order_acquire) != pair || !OnGraphicsThread() ||
        state != State::Recording || !rendered || transferring)
        return;
    context->End(transferBegin.Get());
    transferring = true;
}

void Finish(uint64_t pair, bool valid) {
    const auto sampled = publishedPair.load(std::memory_order_acquire);
    if (!sampled || sampled > pair || !OnGraphicsThread() || state == State::Submitted)
        return;
    valid = valid && sampled == pair;
    if (state == State::Idle) {
        static bool reported{};
        if (!reported && valid) {
            Log("GPU pass trace received no pass events recorded=%u async=%u omitted=%u",
                captured.count, captured.asyncPasses, captured.omitted);
            reported = true;
        }
        ResetCapture();
        return;
    }
    context->End(transferDone.Get());
    context->End(disjoint.Get());
    keep = valid && rendered && transferring && captured.eyes == 3;
    state = State::Submitted;
}

void Poll() {
    if (!OnGraphicsThread() || state != State::Submitted)
        return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT result{};
    const auto ready = context->GetData(disjoint.Get(), &result, sizeof(result), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (ready == S_FALSE)
        return;
    if (ready == S_OK && keep && !result.Disjoint && result.Frequency) {
        PassTimes times;
        const auto pair = publishedPair.load(std::memory_order_acquire);
        if (ReadTimes(result.Frequency, times))
            Report(pair, times);
        else
            Log("GPU pass trace skipped incomplete or unordered timestamps pair=%llu recorded=%u", pair, captured.count);
    }
    ResetCapture();
}
}
