#include "DlssBridge.h"
#include "DlssCompletionGate.h"
#include "DlssRuntime.h"
#include "RenderGraphCommands.h"
#include "UnityTexture.h"
#include "VRStatus.h"
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>

namespace dlss {
namespace {
constexpr auto Hdrp = "UnityEngine.Rendering.HighDefinition";
constexpr size_t ObjectHeader = sizeof(il::Object);
constexpr size_t PipelineSettingsOffset = 32;
constexpr size_t DynamicSettingsOffset = 364;
constexpr size_t InjectionPointOffset = 24;
constexpr size_t DataParametersOffset = 16;
constexpr size_t DataHandlesOffset = 96;
constexpr size_t CameraOffset = 56;
constexpr size_t JitterOffset = 64;
constexpr size_t DrsEnabledOffset = 16;
constexpr size_t DrsDlssOffset = 18;
constexpr size_t DrsTypeOffset = 52;
constexpr size_t DrsForceOffset = 54;
constexpr size_t DrsPercentageOffset = 56;

struct ViewResources {
    void* source;
    void* output;
    void* depth;
    void* motionVectors;
    void* biasColorMask;
};
struct CameraResources {
    ViewResources view;
    bool copyToViews;
    ViewResources otherViews[2];
};
static_assert(sizeof(ViewResources) == 40 && sizeof(CameraResources) == 128);

struct Bindings {
    void* asset{};
    void* pass{};
    void* passEnabled{};
    void* colorMaskMaterial{};
    void* allowDynamicResolution{};
    void* persistHistory{};
    void* cameraCanRender{};
    void* resources{};
    void* width{};
    void* height{};
    void* deltaTime{};
} binding;

struct EyeState {
    EyeCamera eye;
    bool allowDynamicResolution{};
    bool persistHistory{};
    bool cameraCanRender{};
};

struct ActiveFrame {
    void* pipeline{};
    void* previousPass{};
    uint32_t previousPassRoot{};
    bool previousPassEnabled{};
    char* injectionPoint{};
    int previousInjectionPoint{};
    uint32_t pair{};
    uint64_t selection{};
    float scale{};
    int quality{};
    unsigned configuredEyes{};
    unsigned queuedEyes{};
    std::array<EyeState, 2> eyes{};
};

enum class Status { Cold, Starting, Ready, Failed };
std::atomic<Status> status{Status::Cold};
bool installed{}, requested{};
int quality = 2;
constexpr const char* Qualities[]{"Performance", "Balanced", "Quality", "Ultra Performance"};
constexpr int NextQuality[]{3, 0, 1, 2};
constexpr const char* StatusNames[]{"cold", "starting", "ready", "failed"};
std::array<float, 4> optimalScales{};
std::atomic<uint64_t> selectionGeneration{1};
std::mutex selectionNotice;
void* nativePass{};
uint32_t nativePassRoot{};
Runtime runtime;
thread_local ActiveFrame activeFrame;
DlssCompletionGate<> completion;

using ComTexture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
struct Packet {
    std::atomic<uint32_t> ticket{};
    unsigned eye{};
    uint32_t pair{};
    uint64_t epoch{};
    uint64_t selection{};
    Input input;
    std::array<ComTexture, 5> textures;
};
std::array<Packet, 16> packets;
uint32_t nextTicket{};
uint64_t historyEpoch{1};
struct Evaluation {
    uint64_t epoch{}, selection{};
    uint32_t pair{};
    int quality{-1};
    uint32_t width{}, height{};
};
std::array<Evaluation, 2> lastEvaluated;
uint64_t lastAnnouncedSelection{};
uint64_t queued[2]{};
std::atomic<uint64_t> evaluated[2]{};
std::atomic<unsigned> inputWidths[2]{}, inputHeights[2]{};
Microsoft::WRL::ComPtr<ID3D11Device> initializeDevice;
unsigned outputWidth{}, outputHeight{};

void (*originalPass)(void*, void*, void*, void*);
void (*originalSetup)(void*, void* const*, void*, void*, bool, void*, void*);

void* FindNested(void* type, const char* name) {
    void* iterator{};
    if (type)
        while (auto nested = il::class_get_nested_types(type, &iterator))
            if (!strcmp(il::class_get_name(nested), name))
                return nested;
    return nullptr;
}

void* Field(void* type, const char* name, size_t offset, const char* fieldType) {
    return rendergraph::FieldAt(type, name, offset, fieldType) ?
        il::class_get_field_from_name(type, name) : nullptr;
}

bool ValueSize(void* type, int expected) {
    uint32_t alignment{};
    return type && il::class_value_size(type, &alignment) == expected;
}

void* ExactAddress(void* method, uintptr_t rva) {
    auto address = il::Pointer(method);
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
    return base && reinterpret_cast<uintptr_t>(address) == base + rva ? address : nullptr;
}

int EyeIndex(const void* camera) {
    if (camera)
        for (int eye = 0; eye < 2; ++eye)
            if (activeFrame.eyes[eye].eye.camera == camera)
                return eye;
    return -1;
}

void Fail(const char* reason) {
    std::lock_guard lock(selectionNotice);
    if (status.exchange(Status::Failed) != Status::Failed) {
        Log("DLSS failed, resuming native rendering. %s", reason);
        vrstatus::Show(L"DLSS unavailable", L"Native rendering");
    }
}

void __stdcall InitializeEvent(int) {
    if (status.load(std::memory_order_acquire) != Status::Starting)
        return;
    if (runtime.Initialize(initializeDevice.Get(), modulePath.parent_path())) {
        for (size_t mode = 0; mode < optimalScales.size(); ++mode)
            optimalScales[mode] = runtime.OptimalScale(static_cast<int>(mode), outputWidth, outputHeight);
        if (std::any_of(optimalScales.begin(), optimalScales.end(), [](float scale) { return scale > 0; })) {
            status.store(Status::Ready, std::memory_order_release);
            return;
        }
    }
    Fail("NGX could not initialize an upscaled output");
}

void __stdcall EvaluateEvent(int id) {
    const auto ticket = static_cast<uint32_t>(id);
    auto& packet = packets[ticket % packets.size()];
    if (!ticket || packet.ticket.load(std::memory_order_acquire) != ticket)
        return;

    const auto eye = packet.eye;
    auto input = packet.input;
    auto& previous = lastEvaluated[eye];
    input.reset = input.reset || previous.epoch != packet.epoch ||
        previous.pair + 1 != packet.pair || previous.quality != input.quality;
    const bool success = status.load() == Status::Ready && runtime.Evaluate(eye, input);
    completion.Complete(packet.pair, eye, success);
    if (success) {
        previous = {packet.epoch, packet.selection, packet.pair, input.quality, input.width, input.height};
        ++evaluated[eye];
        inputWidths[eye] = input.width;
        inputHeights[eye] = input.height;
    } else {
        Fail("NGX eye evaluation failed");
    }
    for (auto& texture : packet.textures)
        texture.Reset();
    packet.ticket.store(0, std::memory_order_release);
}

bool ValidTexture(ID3D11Texture2D* texture, uint32_t width, uint32_t height, bool output) {
    if (!texture)
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    return owner.Get() == initializeDevice.Get() && desc.SampleDesc.Count == 1 &&
        desc.ArraySize == 1 && desc.Width >= width && desc.Height >= height &&
        (!output || (desc.Width == width && desc.Height == height &&
            (desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)));
}

// HDRP passes a camera-local settings copy by reference to the DRS handler.
void SetupCamera(void* pipeline, void* const* additional, void* camera,
                 void* xrPass, bool cameraRequested, void* settings, void* info) {
    originalSetup(pipeline, additional, camera, xrPass, cameraRequested, settings, info);
    if (!activeFrame.pipeline || activeFrame.pipeline != pipeline)
        return;
    const int eye = EyeIndex(camera);
    if (eye < 0)
        return;
    if (!cameraRequested || !settings || !additional ||
        *additional != activeFrame.eyes[eye].eye.additionalData) {
        Fail("An owned eye camera did not enable dynamic resolution");
        return;
    }

    bool yes = true;
    il::field_set_value(*additional, binding.cameraCanRender, &yes);
    auto* drs = static_cast<unsigned char*>(settings);
    drs[DrsEnabledOffset - ObjectHeader] = 1;
    drs[DrsDlssOffset - ObjectHeader] = 1;
    drs[DrsForceOffset - ObjectHeader] = 1;
    drs[DrsTypeOffset - ObjectHeader] = 0; // DynamicResolutionType.Software
    std::memcpy(drs + DrsPercentageOffset - ObjectHeader, &activeFrame.scale, sizeof(activeFrame.scale));
    activeFrame.configuredEyes |= 1u << eye;
}

bool ReadInputs(void* data, void* hd, Input& input, std::array<ComTexture, 5>& textures) {
    void* arguments[]{static_cast<char*>(data) + DataHandlesOffset};
    auto boxed = il::Invoke(binding.resources, nullptr, arguments);
    if (!boxed)
        return false;
    auto root = il::gchandle_new(boxed, false);
    if (!root)
        return false;
    const auto resources = il::Value<CameraResources>(boxed);
    if (!resources.copyToViews) {
        const auto& view = resources.view;
        void* sources[]{view.source, view.depth, view.motionVectors, view.output, view.biasColorMask};
        for (size_t index = 0; index < textures.size(); ++index)
            if (sources[index])
                textures[index] = NativeTexture(sources[index]);
    }
    il::gchandle_free(root);
    if (resources.copyToViews)
        return false;

    const int width = il::Value<int>(il::Invoke(binding.width, hd));
    const int height = il::Value<int>(il::Invoke(binding.height, hd));
    const float deltaTime = il::Value<float>(il::Invoke(binding.deltaTime));
    if (il::failed || width <= 0 || height <= 0)
        return false;

    input.width = static_cast<uint32_t>(width);
    input.height = static_cast<uint32_t>(height);
    input.outWidth = outputWidth;
    input.outHeight = outputHeight;
    input.color = textures[0].Get();
    input.depth = textures[1].Get();
    input.motion = textures[2].Get();
    input.output = textures[3].Get();
    input.bias = textures[4].Get();
    const char* parameters = static_cast<const char*>(data) + DataParametersOffset;
    std::memcpy(&input.reset, parameters, sizeof(input.reset));
    std::memcpy(&input.preExposure, parameters + 4, sizeof(input.preExposure));
    float jitter[2]{};
    std::memcpy(jitter, static_cast<const char*>(hd) + JitterOffset, sizeof(jitter));
    input.jitterX = -jitter[0];
    input.jitterY = -jitter[1];
    if (std::isfinite(deltaTime) && deltaTime > 0.f)
        input.frameMs = deltaTime * 1000.f;

    return input.width < input.outWidth && input.height < input.outHeight &&
        std::isfinite(input.jitterX) && std::isfinite(input.jitterY) &&
        std::isfinite(input.preExposure) && input.preExposure > 0.f &&
        ValidTexture(input.color, input.width, input.height, false) &&
        ValidTexture(input.depth, input.width, input.height, false) &&
        ValidTexture(input.motion, input.width, input.height, false) &&
        ValidTexture(input.output, input.outWidth, input.outHeight, true) &&
        (!input.bias || ValidTexture(input.bias, input.width, input.height, false));
}

void Upscale(void* self, void* data, void* context, void* info) {
    if (!activeFrame.pipeline || !data) {
        originalPass(self, data, context, info);
        return;
    }

    auto hd = rendergraph::ReferenceAt(data, DataParametersOffset + 24 - ObjectHeader);
    auto camera = hd ? rendergraph::ReferenceAt(hd, CameraOffset) : nullptr;
    const int eye = EyeIndex(camera);
    if (eye < 0) {
        originalPass(self, data, context, info);
        return;
    }
    if (status.load() != Status::Ready)
        return;

    const auto bit = 1u << eye;
    auto command = rendergraph::events.CommandBuffer(context);
    if (!(activeFrame.configuredEyes & bit) || (activeFrame.queuedEyes & bit) || !command) {
        Fail("Unexpected HDRP eye pass or command buffer");
        return;
    }

    uint32_t ticket = ++nextTicket;
    if (!ticket)
        ticket = ++nextTicket;
    auto& packet = packets[ticket % packets.size()];
    if (packet.ticket.load(std::memory_order_acquire)) {
        Fail("The pending graphics queue is full");
        return;
    }

    const bool previousFailure = il::failed;
    il::failed = false;
    Input input;
    std::array<ComTexture, 5> textures;
    const bool valid = ReadInputs(data, hd, input, textures);
    il::failed = previousFailure;
    if (!valid) {
        Log("DLSS eye %d input validation failed. Input=%ux%u output=%ux%u color=%p depth=%p motion=%p target=%p",
            eye, input.width, input.height, outputWidth, outputHeight,
            input.color, input.depth, input.motion, input.output);
        Fail("HDRP did not supply a scaled source and full-sized output");
        return;
    }

    packet.eye = static_cast<unsigned>(eye);
    packet.pair = activeFrame.pair;
    packet.epoch = historyEpoch;
    packet.selection = activeFrame.selection;
    input.quality = activeFrame.quality;
    packet.input = input;
    packet.textures = std::move(textures);
    packet.ticket.store(ticket, std::memory_order_release);
    ++queued[eye];
    activeFrame.queuedEyes |= bit;
    rendergraph::events.Enqueue(command, &EvaluateEvent, static_cast<int>(ticket));
}
}

bool Install() {
    const auto directory = modulePath.parent_path();
    const auto ini = directory / L"SyberiaVR.ini";
    requested = GetPrivateProfileIntW(L"DLSS", L"Enabled", 0, ini.c_str()) != 0;
    quality = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"DLSS", L"Quality", 2, ini.c_str())), 0, 3);
    std::error_code error;
    if (!std::filesystem::is_regular_file(directory / L"nvngx_dlss.dll", error)) {
        if (requested)
            Log("DLSS runtime missing beside SyberiaVR.dll");
        return false;
    }

    const auto pipeline = il::Class(Hdrp, "HDRenderPipeline");
    const auto asset = il::Class(Hdrp, "HDRenderPipelineAsset");
    const auto settings = il::Class(Hdrp, "RenderPipelineSettings");
    const auto drs = il::Class("UnityEngine.Rendering", "GlobalDynamicResolutionSettings");
    const auto pass = il::Class(Hdrp, "DLSSPass");
    const auto parameters = FindNested(pass, "Parameters");
    const auto handles = FindNested(pass, "CameraResourcesHandles");
    const auto resources = FindNested(pass, "CameraResources");
    const auto view = FindNested(pass, "ViewResources");
    const auto data = FindNested(pipeline, "DLSSData");
    const auto hd = il::Class(Hdrp, "HDCamera");
    const auto additional = il::Class(Hdrp, "HDAdditionalCameraData");
    binding.asset = Field(pipeline, "m_Asset", 5312, "UnityEngine.Rendering.HighDefinition.HDRenderPipelineAsset");
    binding.pass = Field(pipeline, "m_DLSSPass", 14064, "UnityEngine.Rendering.HighDefinition.DLSSPass");
    binding.passEnabled = Field(pipeline, "m_DLSSPassEnabled", 14048, "System.Boolean");
    binding.colorMaskMaterial = Field(pipeline, "m_DLSSBiasColorMaskMaterial", 14056, "UnityEngine.Material");
    binding.allowDynamicResolution = Field(additional, "allowDynamicResolution", 166, "System.Boolean");
    binding.persistHistory = Field(additional, "hasPersistentHistory", 176, "System.Boolean");
    binding.cameraCanRender = Field(additional, "cameraCanRenderDLSS", 228, "System.Boolean");
    binding.resources = il::Exact(pass, "GetCameraResources",
        {"UnityEngine.Rendering.HighDefinition.DLSSPass.CameraResourcesHandles&"});
    binding.width = il::Exact(hd, "get_actualWidth");
    binding.height = il::Exact(hd, "get_actualHeight");
    binding.deltaTime = il::Exact("UnityEngine", "Time", "get_unscaledDeltaTime");
    const auto callback = il::Exact(FindNested(pipeline, "<>c"), "<DoDLSSPass>b__910_0",
        {"UnityEngine.Rendering.HighDefinition.HDRenderPipeline.DLSSData",
         "UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraphContext"});
    const auto setup = il::Exact(pipeline, "SetupDLSSForCameraDataAndDynamicResHandler",
        {"UnityEngine.Rendering.HighDefinition.HDAdditionalCameraData&", "UnityEngine.Camera",
         "UnityEngine.Experimental.Rendering.XRPass", "System.Boolean",
         "UnityEngine.Rendering.GlobalDynamicResolutionSettings&"});
    auto callbackAddress = ExactAddress(callback, 0x1C12DE0);
    auto setupAddress = ExactAddress(setup, 0x1B867D0);

    const bool dataLayout = ValueSize(parameters, 80) && ValueSize(drs, 60) &&
        ValueSize(handles, 124) && ValueSize(resources, 128) && ValueSize(view, 40) &&
        Field(parameters, "resetHistory", 16, "System.Boolean") &&
        Field(parameters, "preExposure", 20, "System.Single") &&
        Field(parameters, "hdCamera", 24, "UnityEngine.Rendering.HighDefinition.HDCamera") &&
        Field(data, "parameters", DataParametersOffset, "UnityEngine.Rendering.HighDefinition.DLSSPass.Parameters") &&
        Field(data, "resourceHandles", DataHandlesOffset, "UnityEngine.Rendering.HighDefinition.DLSSPass.CameraResourcesHandles") &&
        Field(resources, "resources", 16, "UnityEngine.Rendering.HighDefinition.DLSSPass.ViewResources") &&
        Field(resources, "copyToViews", 56, "System.Boolean") &&
        Field(view, "source", 16, "UnityEngine.Texture") &&
        Field(view, "output", 24, "UnityEngine.Texture") &&
        Field(view, "depth", 32, "UnityEngine.Texture") &&
        Field(view, "motionVectors", 40, "UnityEngine.Texture") &&
        Field(view, "biasColorMask", 48, "UnityEngine.Texture") &&
        Field(hd, "camera", CameraOffset, "UnityEngine.Camera") &&
        Field(hd, "taaJitter", JitterOffset, "UnityEngine.Vector4");
    const bool settingsLayout = Field(asset, "m_RenderPipelineSettings", PipelineSettingsOffset,
            "UnityEngine.Rendering.HighDefinition.RenderPipelineSettings") &&
        Field(settings, "dynamicResolutionSettings", DynamicSettingsOffset, "UnityEngine.Rendering.GlobalDynamicResolutionSettings") &&
        Field(drs, "DLSSInjectionPoint", InjectionPointOffset, "UnityEngine.Rendering.DynamicResolutionHandler.UpsamplerScheduleType") &&
        Field(drs, "enabled", DrsEnabledOffset, "System.Boolean") &&
        Field(drs, "enableDLSS", DrsDlssOffset, "System.Boolean") &&
        Field(drs, "dynResType", DrsTypeOffset, "UnityEngine.Rendering.DynamicResolutionType") &&
        Field(drs, "forceResolution", DrsForceOffset, "System.Boolean") &&
        Field(drs, "forcedPercentage", DrsPercentageOffset, "System.Single");
    const bool functions = callbackAddress && setupAddress &&
        ExactAddress(binding.resources, 0x1BB75D0) && ExactAddress(binding.width, 0x1CBE650) &&
        ExactAddress(binding.height, 0x1CBE640) && il::Pointer(binding.deltaTime) &&
        rendergraph::events.Bind() && NativeTextureAPI();
    if (!binding.asset || !binding.pass || !binding.passEnabled || !binding.colorMaskMaterial ||
        !binding.allowDynamicResolution || !binding.persistHistory || !binding.cameraCanRender ||
        !dataLayout || !settingsLayout || !functions) {
        Log("DLSS unavailable. Exact HDRP checks data=%d settings=%d functions=%d", dataLayout, settingsLayout, functions);
        return false;
    }

    nativePass = il::object_new(pass);
    nativePassRoot = nativePass ? il::gchandle_new(nativePass, false) : 0;
    if (!nativePassRoot)
        return false;
    auto passHook = MH_CreateHook(callbackAddress, &Upscale, reinterpret_cast<void**>(&originalPass));
    auto setupHook = MH_CreateHook(setupAddress, &SetupCamera, reinterpret_cast<void**>(&originalSetup));
    if (passHook == MH_OK && setupHook == MH_OK) {
        const auto enablePass = MH_EnableHook(callbackAddress);
        const auto enableSetup = MH_EnableHook(setupAddress);
        installed = enablePass == MH_OK && enableSetup == MH_OK;
    }
    if (!installed) {
        if (passHook == MH_OK)
            MH_RemoveHook(callbackAddress);
        if (setupHook == MH_OK)
            MH_RemoveHook(setupAddress);
        il::gchandle_free(nativePassRoot);
        nativePassRoot = 0;
        nativePass = nullptr;
    }
    Log("DLSS installed=%d requested=%d quality=%d hooks=%d/%d (Ctrl+F3 toggles, Shift+F3 cycles)",
        installed, requested, quality, passHook, setupHook);
    return installed;
}

void QueueInitialize(ID3D11Texture2D* target, void (*issueEvent)(void*, int)) {
    if (!installed || !requested || !target || status.load() != Status::Cold)
        return;
    D3D11_TEXTURE2D_DESC desc{};
    target->GetDesc(&desc);
    outputWidth = desc.Width;
    outputHeight = desc.Height;
    target->GetDevice(&initializeDevice);
    status.store(Status::Starting, std::memory_order_release);
    issueEvent(reinterpret_cast<void*>(&InitializeEvent), 0);
}

void Invalidate() {
    ++historyEpoch;
}

void ObserveCamera(void* source, uint64_t generation, uint64_t level) {
    if (!installed)
        return;
    static void* previousSource{};
    static uint64_t previousGeneration{}, previousLevel{};
    if (source != previousSource || generation != previousGeneration || level != previousLevel)
        Invalidate();
    previousSource = source;
    previousGeneration = generation;
    previousLevel = level;
}

namespace {
void SelectionChanged(const char* key) {
    std::lock_guard lock(selectionNotice);
    Invalidate();
    ++selectionGeneration;
    Log("%s DLSS requested=%s", key, requested ? Qualities[quality] : "Off");
    if (status.load() == Status::Failed) {
        vrstatus::Show(L"DLSS unavailable", L"Native rendering");
        return;
    }
    if (!requested) {
        vrstatus::Show(L"DLSS Off", L"Native rendering");
        return;
    }
    wchar_t title[48]{};
    swprintf_s(title, L"DLSS %hs", Qualities[quality]);
    vrstatus::Show(title, L"Applying preset");
}

bool ControlsAvailable(const char* key) {
    if (installed && status.load() != Status::Failed)
        return true;
    Log("%s DLSS unavailable", key);
    vrstatus::Show(L"DLSS unavailable", L"Native rendering");
    return false;
}
}

void Toggle() {
    if (ControlsAvailable("Ctrl+F3")) {
        requested = !requested;
        SelectionChanged("Ctrl+F3");
    }
}

void CyclePreset() {
    if (!ControlsAvailable("Shift+F3"))
        return;
    const bool ready = status.load(std::memory_order_acquire) == Status::Ready;
    auto next = NextQuality[quality];
    while (ready && optimalScales[next] <= 0 && next != quality)
        next = NextQuality[next];
    quality = next;
    requested = true;
    SelectionChanged("Shift+F3");
}

Scope::Scope(void* pipeline, const std::array<EyeCamera, 2>& eyes, uint32_t pair) {
    if (!pipeline || !installed || !requested || activeFrame.pipeline ||
        status.load(std::memory_order_acquire) != Status::Ready)
        return;
    const float scale = optimalScales[quality];
    if (scale <= 0) {
        requested = false;
        Log("DLSS %s unavailable at %ux%u output", Qualities[quality], outputWidth, outputHeight);
        vrstatus::Show(L"DLSS preset unavailable", L"Native rendering");
        return;
    }

    void* asset{}, *material{};
    il::field_get_value(pipeline, binding.asset, &asset);
    il::field_get_value(pipeline, binding.colorMaskMaterial, &material);
    if (!asset || !material || !eyes[0].camera || !eyes[1].camera || eyes[0].camera == eyes[1].camera ||
        !eyes[0].additionalData || !eyes[1].additionalData || eyes[0].additionalData == eyes[1].additionalData) {
        Fail("HDRP eye cameras or DLSS material are unavailable");
        return;
    }

    ActiveFrame next{};
    next.pipeline = pipeline;
    next.pair = pair;
    next.selection = selectionGeneration.load();
    next.scale = scale;
    next.quality = quality;
    next.injectionPoint = static_cast<char*>(asset) + PipelineSettingsOffset +
        (DynamicSettingsOffset - ObjectHeader) + (InjectionPointOffset - ObjectHeader);
    std::memcpy(&next.previousInjectionPoint, next.injectionPoint, sizeof(int));
    il::field_get_value(pipeline, binding.pass, &next.previousPass);
    il::field_get_value(pipeline, binding.passEnabled, &next.previousPassEnabled);
    if (next.previousPass) {
        next.previousPassRoot = il::gchandle_new(next.previousPass, false);
        if (!next.previousPassRoot) {
            Fail("Could not retain the previous HDRP pass");
            return;
        }
    }
    if (!completion.Arm(pair)) {
        if (next.previousPassRoot)
            il::gchandle_free(next.previousPassRoot);
        Fail("The stereo completion queue is full");
        return;
    }

    const int beforePost = 0;
    std::memcpy(next.injectionPoint, &beforePost, sizeof(beforePost));
    il::field_set_value_object(pipeline, binding.pass, nativePass);
    bool yes = true;
    for (size_t index = 0; index < eyes.size(); ++index) {
        auto& saved = next.eyes[index];
        saved.eye = eyes[index];
        auto additional = saved.eye.additionalData;
        il::field_get_value(additional, binding.allowDynamicResolution, &saved.allowDynamicResolution);
        il::field_get_value(additional, binding.persistHistory, &saved.persistHistory);
        il::field_get_value(additional, binding.cameraCanRender, &saved.cameraCanRender);
        il::field_set_value(additional, binding.allowDynamicResolution, &yes);
        il::field_set_value(additional, binding.persistHistory, &yes);
    }
    activeFrame = next;
    applied = true;
}

Scope::~Scope() {
    if (!applied)
        return;
    if (activeFrame.configuredEyes != 3 || activeFrame.queuedEyes != 3)
        Fail("HDRP did not record DLSS for both eyes");
    for (auto& saved : activeFrame.eyes) {
        auto additional = saved.eye.additionalData;
        il::field_set_value(additional, binding.allowDynamicResolution, &saved.allowDynamicResolution);
        il::field_set_value(additional, binding.persistHistory, &saved.persistHistory);
        il::field_set_value(additional, binding.cameraCanRender, &saved.cameraCanRender);
    }
    std::memcpy(activeFrame.injectionPoint, &activeFrame.previousInjectionPoint, sizeof(int));
    il::field_set_value_object(activeFrame.pipeline, binding.pass, activeFrame.previousPass);
    il::field_set_value(activeFrame.pipeline, binding.passEnabled, &activeFrame.previousPassEnabled);
    if (activeFrame.previousPassRoot)
        il::gchandle_free(activeFrame.previousPassRoot);
    activeFrame = {};
}

bool PairSucceeded(uint32_t pair) {
    if (!completion.Consume(pair)) {
        Fail("Incomplete DLSS stereo pair rejected");
        return false;
    }
    const auto& left = lastEvaluated[0];
    const auto& right = lastEvaluated[1];
    if (left.pair == pair && right.pair == pair && left.selection) {
        if (left.selection != right.selection || left.quality != right.quality) {
            Fail("DLSS preset differed between eyes");
            return false;
        }
        if (lastAnnouncedSelection == left.selection)
            return true;
        std::lock_guard lock(selectionNotice);
        if (left.selection != selectionGeneration.load() || status.load() != Status::Ready)
            return true;
        lastAnnouncedSelection = left.selection;
        wchar_t title[48]{}, detail[96]{};
        swprintf_s(title, L"DLSS %hs", Qualities[left.quality]);
        swprintf_s(detail, L"%u x %u to %u x %u per eye", left.width, left.height, outputWidth, outputHeight);
        vrstatus::Show(title, detail);
        Log("DLSS applied=%s pair=%u inputs=%ux%u/%ux%u output=%ux%u", Qualities[left.quality],
            pair, left.width, left.height, right.width, right.height, outputWidth, outputHeight);
    }
    return true;
}

void Report() {
    if (!installed)
        return;
    const auto current = status.load(std::memory_order_acquire);
    Log("DLSS requested=%s status=%s scale=%.3f%% output=%ux%u queued=%llu/%llu evaluated=%llu/%llu input=%ux%u/%ux%u",
        requested ? Qualities[quality] : "Off", StatusNames[static_cast<int>(current)],
        requested && current == Status::Ready ? optimalScales[quality] : 100.f, outputWidth, outputHeight,
        queued[0], queued[1], evaluated[0].load(), evaluated[1].load(),
        inputWidths[0].load(), inputHeights[0].load(), inputWidths[1].load(), inputHeights[1].load());
}
}
