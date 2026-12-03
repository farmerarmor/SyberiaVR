#include "HdrpTiming.h"
#include "Il2Cpp.h"
#include "NativeVrsPass.h"
#include "GpuPassTrace.h"
#include <MinHook.h>

namespace hdrptiming {
namespace {
// The exact Win64 build passes its 8-byte context in a general-purpose
// register and its larger by-value structs through pointers to caller copies.
using CullFn = bool(*)(void*, void*, void*, void*, void*, void*, void*, void*);
using RequestFn = void(*)(void*, void*, void*, void*, void*, void*);
using RecordFn = void(*)(void*, void*, void*, void*, void*, void*, void*, void*);
using GraphFn = void(*)(void*, void*);
using SubmitFn = void(*)(void*);

CullFn originalCull{};
RequestFn originalRequest{};
RecordFn originalRecord{};
GraphFn originalCompile{}, originalExecute{};
SubmitFn originalSubmit{};

bool Cull(void* camera, void* hdCamera, void* context, void* sky,
          void* parameters, void* asset, void* results, void* method) {
    PhaseScope timing(Phase::Cull);
    return originalCull(camera, hdCamera, context, sky, parameters, asset, results, method);
}

void Request(void* pipeline, void* request, void* context, void* commands,
             void* aov, void* method) {
    PhaseScope timing(Phase::Request);
    nativevrs::RequestScope eyeRequest(request);
    gpupasstrace::RequestScope profiling(request);
    originalRequest(pipeline, request, context, commands, aov, method);
}

void Record(void* pipeline, void* request, void* aov, void* buffers,
            void* customBuffers, void* context, void* commands, void* method) {
    PhaseScope timing(Phase::GraphRecord);
    originalRecord(pipeline, request, aov, buffers, customBuffers, context, commands, method);
}

void Compile(void* graph, void* method) {
    PhaseScope timing(Phase::GraphCompile);
    originalCompile(graph, method);
}

void Execute(void* graph, void* method) {
    PhaseScope timing(Phase::GraphExecute);
    originalExecute(graph, method);
}

void Submit(void* context) {
    PhaseScope timing(Phase::UnitySubmit);
    originalSubmit(context);
}

void* ManagedTarget(void* method, uintptr_t expectedRva, bool isStatic = false,
                    const char* returnType = "System.Void") {
    auto target = il::Pointer(method);
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
    if (!target || reinterpret_cast<uintptr_t>(target) != base + expectedRva ||
        bool(il::method_get_flags(method, nullptr) & 0x10) != isStatic ||
        il::Type(il::method_get_return_type(method)) != returnType)
        return nullptr;
    return target;
}

void* NativeSubmit(void* contextClass) {
    auto wrapper = il::Exact(contextClass, "Submit_Internal_Injected",
                             {"UnityEngine.Rendering.ScriptableRenderContext&"});
    if (!ManagedTarget(wrapper, 0x1E3EF40, true))
        return nullptr;
    auto target = il::resolve_icall(
        "UnityEngine.Rendering.ScriptableRenderContext::Submit_Internal_Injected(UnityEngine.Rendering.ScriptableRenderContext&)");
    MEMORY_BASIC_INFORMATION region{};
    if (!target || !VirtualQuery(target, &region, sizeof(region)) ||
        region.AllocationBase != GetModuleHandleW(L"UnityPlayer.dll") ||
        !(region.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return nullptr;
    return target;
}

template<class Fn>
uint64_t Hook(Phase phase, const char* name, void* target, Fn detour, Fn& original) {
    if (!target) {
        Log("HDRP timing %s unavailable after binding checks", name);
        return 0;
    }
    const auto created = MH_CreateHook(target, reinterpret_cast<void*>(detour),
                                       reinterpret_cast<void**>(&original));
    const auto enabled = created == MH_OK ? MH_EnableHook(target) : created;
    if (created == MH_OK && enabled != MH_OK)
        MH_RemoveHook(target);
    Log("HDRP timing %s target=%p create=%d enable=%d", name, target, created, enabled);
    return enabled == MH_OK ? Bit(phase) : 0;
}
}

bool Install(void* pipelineClass, void* requestClass, void* contextClass,
             bool depthOfFieldHook, bool recordPhases) {
    constexpr auto hd = "UnityEngine.Rendering.HighDefinition";
    constexpr auto context = "UnityEngine.Rendering.ScriptableRenderContext";
    constexpr auto request = "UnityEngine.Rendering.HighDefinition.HDRenderPipeline.RenderRequest";
    constexpr auto aov = "UnityEngine.Rendering.HighDefinition.AOVRequestData";
    constexpr auto commands = "UnityEngine.Rendering.CommandBuffer";
    constexpr auto parameters = "UnityEngine.Rendering.ScriptableCullingParameters";
    constexpr auto buffers = "System.Collections.Generic.List<UnityEngine.Rendering.RTHandle>";
    auto isValueType = reinterpret_cast<bool(*)(void*)>(
        GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"), "il2cpp_class_is_valuetype"));
    auto valueSize = [isValueType](void* cls) {
        uint32_t alignment{};
        return cls && isValueType && isValueType(cls) ? il::class_value_size(cls, &alignment) : 0;
    };

    const bool contextMatches = valueSize(contextClass) == sizeof(void*);
    uint64_t requestMask{};
    const bool requestMatches = contextMatches && valueSize(requestClass) == 376 &&
        valueSize(il::Class(hd, "AOVRequestData")) > 8;
    if (requestMatches) {
        auto execute = il::Exact(pipelineClass, "ExecuteRenderRequest", {request, context, commands, aov});
        requestMask = Hook(Phase::Request, "ExecuteRenderRequest", ManagedTarget(execute, 0x1B152F0),
                           &Request, originalRequest);
    }
    if (!recordPhases)
        return requestMask != 0;

    uint64_t mask = requestMask | (depthOfFieldHook ? Bit(Phase::DepthOfFieldHook) : 0);
    if (contextMatches) {
        if (valueSize(il::Class("UnityEngine.Rendering", "ScriptableCullingParameters")) == 1584) {
            auto cull = il::Exact(pipelineClass, "TryCull", {
                "UnityEngine.Camera", "UnityEngine.Rendering.HighDefinition.HDCamera", context,
                "UnityEngine.Rendering.HighDefinition.SkyManager", parameters,
                "UnityEngine.Rendering.HighDefinition.HDRenderPipelineAsset",
                "UnityEngine.Rendering.HighDefinition.HDRenderPipeline.HDCullingResults&"});
            mask |= Hook(Phase::Cull, "TryCull", ManagedTarget(cull, 0x1B99FE0, true, "System.Boolean"),
                         &Cull, originalCull);
        }
        if (requestMatches) {
            auto record = il::Exact(pipelineClass, "RecordRenderGraph", {request, aov, buffers, buffers, context, commands});
            mask |= Hook(Phase::GraphRecord, "RecordRenderGraph", ManagedTarget(record, 0x1B4B6B0),
                         &Record, originalRecord);
        }
        mask |= Hook(Phase::UnitySubmit, "Submit_Internal_Injected", NativeSubmit(contextClass),
                     &Submit, originalSubmit);
    }

    auto graph = il::Class("UnityEngine.Experimental.Rendering.RenderGraphModule", "RenderGraph");
    auto compile = il::Exact(graph, "CompileRenderGraph");
    auto execute = il::Exact(graph, "ExecuteRenderGraph");
    mask |= Hook(Phase::GraphCompile, "CompileRenderGraph", ManagedTarget(compile, 0x1A40D70),
                 &Compile, originalCompile);
    mask |= Hook(Phase::GraphExecute, "ExecuteRenderGraph", ManagedTarget(execute, 0x1A42A30),
                 &Execute, originalExecute);
    bindings.store(mask, std::memory_order_release);
    Log("HDRP timing installed bindingMask=0x%llx for wall-clock phases and main-thread cycles", mask);
    return requestMask != 0;
}
}
