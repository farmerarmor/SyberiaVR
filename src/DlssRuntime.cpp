#include "DlssRuntime.h"
#include "Log.h"
#include "nvsdk_ngx_helpers_d3d.h"
#include <algorithm>
#include <cmath>

namespace dlss {
namespace {
bool Good(const char* stage, NVSDK_NGX_Result result) {
    if (NVSDK_NGX_FAILED(result)) {
        Log("DLSS %s failed result=0x%08x", stage, (unsigned)result);
        return false;
    }
    return true;
}
class ContextScope {
    ID3D11DeviceContext1* context;
    Microsoft::WRL::ComPtr<ID3DDeviceContextState> saved;

  public:
    ContextScope(ID3D11DeviceContext1* c, ID3DDeviceContextState* state) : context(state ? c : nullptr) {
        if (context)
            context->SwapDeviceContextState(state, &saved);
    }
    ~ContextScope() {
        if (context) {
            context->ClearState();
            context->SwapDeviceContextState(saved.Get(), nullptr);
        }
    }
};
} // namespace
bool Runtime::Initialize(ID3D11Device* d, const std::filesystem::path& path) {
    if (!d)
        return false;
    if (initialized)
        return device.Get() == d && capabilities;
    Com<ID3D11Device1> d1;
    if (FAILED(d->QueryInterface(IID_PPV_ARGS(&d1))))
        return false;
    Com<ID3D11DeviceContext> c;
    d->GetImmediateContext(&c);
    if (FAILED(c.As(&context)))
        return false;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0}, selected{};
    if (FAILED(d1->CreateDeviceContextState(0, levels, 2, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                            &selected, &privateState)))
        return false;
    ContextScope scope(context.Get(), privateState.Get());
    directory = path;
    auto logs = directory / L"ngx-logs";
    std::error_code error;
    std::filesystem::create_directories(logs, error);
    if (error)
        return false;
    const wchar_t* paths[] = {directory.c_str()};
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo = {paths, 1};
    auto result = NVSDK_NGX_D3D11_Init_with_ProjectID("de1ba530-1ef8-458e-8819-cfe42c760e5c",
                                                      NVSDK_NGX_ENGINE_TYPE_CUSTOM, "SyberiaVR", logs.c_str(),
                                                      d, &common);
    if (!Good("initialize", result))
        return false;
    device = d;
    initialized = true;
    if (!Good("capabilities", NVSDK_NGX_D3D11_GetCapabilityParameters(&capabilities)))
        return false;
    int available{};
    if (NVSDK_NGX_FAILED(capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available)) ||
        !available) {
        Log("DLSS super-resolution unavailable on this device");
        return false;
    }
    return true;
}
float Runtime::OptimalScale(int mode, uint32_t ow, uint32_t oh) {
    if (!capabilities || mode < 0 || mode > 3 || !ow || !oh)
        return 0.f;
    capabilities->Set(NVSDK_NGX_Parameter_Width, ow);
    capabilities->Set(NVSDK_NGX_Parameter_Height, oh);
    capabilities->Set(NVSDK_NGX_Parameter_PerfQualityValue, mode);
    void* callback{};
    capabilities->Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback);
    if (!callback)
        return 0.f;
    if (!Good("optimal settings",
              reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(callback)(capabilities)))
        return 0.f;
    unsigned w{}, h{};
    if (NVSDK_NGX_FAILED(capabilities->Get(NVSDK_NGX_Parameter_OutWidth, &w)) ||
        NVSDK_NGX_FAILED(capabilities->Get(NVSDK_NGX_Parameter_OutHeight, &h)) || !w || !h || w > ow ||
        h > oh)
        return 0.f;
    const float percent = 100.f * std::min(float(w) / ow, float(h) / oh);
    if (!std::isfinite(percent) || percent < 25 || percent >= 100)
        return 0.f;
    Log("DLSS NGX quality=%d optimal=%ux%u output=%ux%u scale=%.4f%%", mode, w, h, ow, oh, percent);
    return percent;
}
Runtime::Eye* Runtime::Feature(int eye, const Input& in) {
    auto& list = eyes[eye];
    for (auto& e : list)
        if (e.w == in.width && e.h == in.height && e.ow == in.outWidth && e.oh == in.outHeight &&
            e.mode == in.quality)
            return &e;
    // Keep a small bounded set of dimension changes alive rather than releasing
    // resources still referenced by an earlier queued GPU frame.
    if (list.size() >= 12) {
        Log("DLSS eye mode/dimension cache full; native fallback requested");
        return nullptr;
    }
    Eye next;
    auto result = NVSDK_NGX_D3D11_AllocateParameters(&next.params);
    if (!Good("allocate eye parameters", result))
        return nullptr;
    next.params->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    const auto renderPreset = in.quality == 0 ? NVSDK_NGX_DLSS_Hint_Render_Preset_M
                            : in.quality == 3 ? NVSDK_NGX_DLSS_Hint_Render_Preset_L
                                              : NVSDK_NGX_DLSS_Hint_Render_Preset_K;
    for (auto key : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                     NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
                     NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
                     NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance})
        next.params->Set(key, static_cast<unsigned>(renderPreset));
    NVSDK_NGX_DLSS_Create_Params create{};
    create.Feature = {in.width, in.height, in.outWidth, in.outHeight,
                      static_cast<NVSDK_NGX_PerfQuality_Value>(in.quality)};
    // Match HDRP's real input conventions: HDR, low-resolution non-jittered
    // normalized motion vectors and reversed depth. NGX histories never alias.
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                  NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    result = NGX_D3D11_CREATE_DLSS_EXT(context.Get(), &next.feature, next.params, &create);
    if (!Good("create eye", result)) {
        NVSDK_NGX_D3D11_DestroyParameters(next.params);
        return nullptr;
    }
    next.w = in.width;
    next.h = in.height;
    next.ow = in.outWidth;
    next.oh = in.outHeight;
    next.mode = in.quality;
    Log("DLSS eye=%d feature=%p params=%p input=%ux%u output=%ux%u quality=%d requestedPreset=%d", eye,
        next.feature, next.params, next.w, next.h, next.ow, next.oh, in.quality, renderPreset);
    if (auto library = GetModuleHandleW(L"nvngx_dlss.dll")) {
        wchar_t file[32768]{};
        if (GetModuleFileNameW(library, file, 32768))
            Log("DLSS loaded runtime=%ls", file);
    }
    list.push_back(std::move(next));
    return &list.back();
}
bool Runtime::Evaluate(int eye, const Input& in) {
    if (!initialized || !capabilities || eye < 0 || eye > 1 || in.quality < 0 || in.quality > 3 ||
        !in.color || !in.depth || !in.motion ||
        !in.output || in.color == in.output || !in.width || !in.height || in.width > in.outWidth ||
        in.height > in.outHeight || !std::isfinite(in.preExposure) || in.preExposure <= 0)
        return false;
    // NGX D3D11 preserves the immediate context during evaluation.
    auto state = Feature(eye, in);
    if (!state)
        return false;
    for (const auto& other : eyes[1 - eye])
        if (other.feature == state->feature || other.params == state->params) {
            Log("DLSS eye isolation rejected");
            return false;
        }
    state->color = in.color;
    state->depth = in.depth;
    state->motion = in.motion;
    state->output = in.output;
    state->bias = in.bias;
    NVSDK_NGX_D3D11_DLSS_Eval_Params eval{};
    eval.Feature.pInColor = in.color;
    eval.Feature.pInOutput = in.output;
    eval.pInDepth = in.depth;
    eval.pInMotionVectors = in.motion;
    eval.pInBiasCurrentColorMask = in.bias;
    eval.InJitterOffsetX = in.jitterX;
    eval.InJitterOffsetY = in.jitterY;
    eval.InMVScaleX = -float(in.width);
    eval.InMVScaleY = -float(in.height);
    eval.InRenderSubrectDimensions = {in.width, in.height};
    eval.InReset = in.reset || !state->evaluations;
    eval.InPreExposure = in.preExposure;
    eval.InExposureScale = 1;
    eval.InFrameTimeDeltaInMsec = std::clamp(in.frameMs, 1.f, 100.f);
    eval.InIndicatorInvertYAxis = 1;
    if (!Good("evaluate eye",
              NGX_D3D11_EVALUATE_DLSS_EXT(context.Get(), state->feature, state->params, &eval)))
        return false;
    ++state->evaluations;
    return true;
}
uint64_t Runtime::Evaluations(int eye) const {
    uint64_t result{};
    if (eye >= 0 && eye < 2)
        for (const auto& item : eyes[eye])
            result += item.evaluations;
    return result;
}
bool Runtime::Shutdown() {
    if (!initialized)
        return true;
    D3D11_QUERY_DESC description{D3D11_QUERY_EVENT, 0};
    Com<ID3D11Query> fence;
    if (FAILED(device->CreateQuery(&description, &fence)))
        return false;
    context->End(fence.Get());
    context->Flush();
    auto deadline = GetTickCount64() + 10000;
    while (context->GetData(fence.Get(), nullptr, 0, 0) == S_FALSE) {
        if (GetTickCount64() > deadline)
            return false;
        Sleep(1);
    }
    bool good = true;
    {
        ContextScope scope(context.Get(), privateState.Get());
        for (auto& list : eyes) {
            for (auto& item : list) {
                if (item.feature)
                    good =
                        Good("release completed eye", NVSDK_NGX_D3D11_ReleaseFeature(item.feature)) && good;
                if (item.params)
                    good = Good("release eye parameters", NVSDK_NGX_D3D11_DestroyParameters(item.params)) &&
                           good;
            }
            list.clear();
        }
        if (capabilities)
            good = Good("release capabilities", NVSDK_NGX_D3D11_DestroyParameters(capabilities)) && good;
        capabilities = nullptr;
        good = Good("shutdown", NVSDK_NGX_D3D11_Shutdown1(device.Get())) && good;
    }
    initialized = false;
    privateState.Reset();
    context.Reset();
    device.Reset();
    return good;
}
} // namespace dlss
