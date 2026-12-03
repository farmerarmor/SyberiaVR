#include "CameraPostEffects.h"
#include "HdrpTiming.h"
#include "Il2Cpp.h"
#include "GpuPassTrace.h"
#include "RenderGraphCommands.h"
#include <MinHook.h>
#include <array>
#include <string>

namespace postfx {namespace {
void* eyes[2]{};void* setEnabled{};void* isEnabled{};int dof=-1;
bool installed{},disableDof=true;uint64_t reportAt{};
unsigned applied[2]{},suppressed[2]{},observed[2]{},remaining[2]{};
void(*aggregate)(void*,void*,void*,void*,void*);

struct Effect {
    const wchar_t* setting;
    const char* name;
    int flag;
    bool suppress{};
    std::array<int, 2> enabledAtCompletion{-1, -1};
};

std::array effects{
    Effect{L"DisableMotionBlur", "MotionBlur", 82},
    Effect{L"DisableBloom", "Bloom", 84},
    Effect{L"DisableLensFlareDataDriven", "LensFlareDataDriven", 97},
    Effect{L"DisableChromaticAberration", "ChromaticAberration", 86},
    Effect{L"DisableLensDistortion", "LensDistortion", 85},
    Effect{L"DisableVignette", "Vignette", 87},
    Effect{L"DisableFilmGrain", "FilmGrain", 89},
};

bool (*readFlagDirect)(const void*, int, void*){};
void (*writeFlagDirect)(void*, int, bool, void*){};

struct LightingComparison {
    bool available{}, requested{};
    int litMode{-1}, tile{-1}, compute{-1};
    std::array<void*, 3> fields{}, validatedMaterials{};
    void* getShader{};
    void* getPassCount{};
    void* isSupported{};
    unsigned changed[2]{};
} lighting;

int FrameFlag(void* enumClass, const char* name) {
    auto literal = enumClass ? il::class_get_field_from_name(enumClass, name) : nullptr;
    int value = -1;
    if (literal && (il::field_get_flags(literal) & 0x50) == 0x50)
        il::field_static_get_value(literal, &value);
    return value;
}

void BindDirectFrameFlags() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
    auto reader = il::Pointer(isEnabled);
    auto writer = il::Pointer(setEnabled);
    if (reinterpret_cast<uintptr_t>(reader) != base + 0x1BBE050 ||
        reinterpret_cast<uintptr_t>(writer) != base + 0x1BC1300)
        return;
    readFlagDirect = reinterpret_cast<decltype(readFlagDirect)>(reader);
    writeFlagDirect = reinterpret_cast<decltype(writeFlagDirect)>(writer);
}

bool BindLighting(void* enumClass) {
    if (!readFlagDirect || !writeFlagDirect)
        return false;
    lighting.litMode = FrameFlag(enumClass, "LitShaderMode");
    lighting.tile = FrameFlag(enumClass, "DeferredTile");
    lighting.compute = FrameFlag(enumClass, "ComputeLightEvaluation");
    if (lighting.litMode != 0 || lighting.tile != 122 || lighting.compute != 123)
        return false;

    constexpr std::array names{"s_DeferredTileMat", "s_DeferredTileRegularLightingMat",
        "s_DeferredTileSplitLightingMat"};
    auto pipeline = il::Class("UnityEngine.Rendering.HighDefinition", "HDRenderPipeline");
    auto object = il::Class("UnityEngine", "Object");
    if (!pipeline || !rendergraph::FieldAt(object, "m_CachedPtr", sizeof(il::Object), "System.IntPtr"))
        return false;
    for (unsigned i = 0; i < names.size(); ++i) {
        auto field = il::class_get_field_from_name(pipeline, names[i]);
        if (!field || !(il::field_get_flags(field) & 0x10) ||
            il::Type(il::field_get_type(field)) != "UnityEngine.Material")
            return false;
        lighting.fields[i] = field;
    }
    lighting.getShader = il::Exact("UnityEngine", "Material", "get_shader");
    lighting.getPassCount = il::Exact("UnityEngine", "Material", "get_passCount");
    lighting.isSupported = il::Exact("UnityEngine", "Shader", "get_isSupported");
    if (!il::Pointer(lighting.getShader) || !il::Pointer(lighting.getPassCount) ||
        !il::Pointer(lighting.isSupported))
        return false;
    return true;
}

bool RasterMaterialsReady() {
    std::array<void*, 3> materials{};
    for (unsigned i = 0; i < materials.size(); ++i) {
        il::field_static_get_value(lighting.fields[i], &materials[i]);
        if (!materials[i] || !rendergraph::ReferenceAt(materials[i], sizeof(il::Object)))
            return false;
    }
    if (materials == lighting.validatedMaterials)
        return true;

    // HDRP uses both the indirect tile pass and its full-screen fallback.
    const bool previousFailure = il::failed;
    il::failed = false;
    bool supported = true;
    for (auto material : materials) {
        auto shader = il::Invoke(lighting.getShader, material);
        if (!shader || !il::Value<bool>(il::Invoke(lighting.isSupported, shader)) ||
            il::Value<int>(il::Invoke(lighting.getPassCount, material)) < 2) {
            supported = false;
            break;
        }
    }
    supported = supported && !il::failed;
    il::failed = previousFailure;
    if (supported)
        lighting.validatedMaterials = materials;
    return supported;
}

gpupasstrace::DeferredLighting LightingMode(const void* frame) {
    using Mode = gpupasstrace::DeferredLighting;
    if (!lighting.available || !frame || !readFlagDirect(frame, lighting.litMode, nullptr))
        return Mode::Unknown;
    if (!readFlagDirect(frame, lighting.tile, nullptr))
        return Mode::Untiled;
    return readFlagDirect(frame, lighting.compute, nullptr) ? Mode::Compute : Mode::Raster;
}

int Eye(void* camera){for(int i=0;i<2;++i)if(camera&&camera==eyes[i])return i;return -1;}
int ReadFlag(void* frame, int flag) {
    if (readFlagDirect)
        return readFlagDirect(frame, flag, nullptr);
    void* args[]{&flag};
    auto result = il::Invoke(isEnabled, frame, args);
    return result ? static_cast<int>(il::Value<bool>(result)) : -1;
}

bool ClearFlag(void* frame, int flag) {
    if (writeFlagDirect) {
        writeFlagDirect(frame, flag, false, nullptr);
        return true;
    }
    bool off = false, ok{};
    void* args[]{&flag, &off};
    il::Invoke(setEnabled, frame, args, &ok);
    return ok && !il::failed;
}
void Aggregate(void* frame,void* camera,void* data,void* asset,void* info){
    aggregate(frame,camera,data,asset,info);
    const int eye = Eye(camera);
    if (!installed || eye < 0 || !frame)
        return;
    const bool previousFailure = il::failed;
    il::failed = false;
    if (disableDof) {
        hdrptiming::PhaseScope timing(hdrptiming::Phase::DepthOfFieldHook);
        if (ReadFlag(frame, dof) == 1)
            ++suppressed[eye];
        if (ClearFlag(frame, dof))
            ++applied[eye];
    }
    for (const auto& effect : effects)
        if (effect.suppress)
            ClearFlag(frame, effect.flag);
    il::failed = previousFailure;
    // The light-list pass reads this same flag to emit draw-indirect arguments
    // instead of dispatch-indirect arguments. Set it before HDRP records either.
    if (lighting.requested && LightingMode(frame) == gpupasstrace::DeferredLighting::Compute &&
        RasterMaterialsReady()) {
        writeFlagDirect(frame, lighting.compute, false, nullptr);
        ++lighting.changed[eye];
    }
}
}
bool Install(){
    const auto ini = modulePath.parent_path() / L"SyberiaVR.ini";
    disableDof=GetPrivateProfileIntW(L"Render",L"DisableDepthOfField",1,ini.c_str())!=0;
    auto frame=il::Class("UnityEngine.Rendering.HighDefinition","FrameSettings"),field=il::Class("UnityEngine.Rendering.HighDefinition","FrameSettingsField");
    uint32_t align{};auto literal=field?il::class_get_field_from_name(field,"DepthOfField"):nullptr;
    if(!frame||!field||!literal||il::class_value_size(frame,&align)!=64||il::class_value_size(field,&align)!=4||(il::field_get_flags(literal)&0x50)!=0x50)return false;
    il::field_static_get_value(literal,&dof);if(dof<0||dof>=128)return false;
    setEnabled=il::Exact(frame,"SetEnabled",{"UnityEngine.Rendering.HighDefinition.FrameSettingsField","System.Boolean"});isEnabled=il::Exact(frame,"IsEnabled",{"UnityEngine.Rendering.HighDefinition.FrameSettingsField"});
    auto method=il::Exact(frame,"AggregateFrameSettings",{"UnityEngine.Rendering.HighDefinition.FrameSettings&","UnityEngine.Camera","UnityEngine.Rendering.HighDefinition.HDAdditionalCameraData","UnityEngine.Rendering.HighDefinition.HDRenderPipelineAsset"});
    auto pointer=il::Pointer(method);if(!pointer||!setEnabled||!isEnabled)return false;
    BindDirectFrameFlags();
    for (auto& effect : effects) {
        if (!GetPrivateProfileIntW(L"Render", effect.setting, 0, ini.c_str()))
            continue;
        const int flag = FrameFlag(field, effect.name);
        effect.suppress = flag == effect.flag && flag != dof;
        Log("VR %s suppression binding=%d frameSettingsField=%d", effect.name, effect.suppress, flag);
    }
    if (GetPrivateProfileIntW(L"Performance", L"DeferredLightingComparison", 0, ini.c_str())) {
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
        lighting.available = reinterpret_cast<uintptr_t>(pointer) == base + 0x1BBD010 && BindLighting(field);
        Log("VR deferred lighting comparison available=%d (Ctrl+F9 compares)", lighting.available);
    }
    auto create=MH_CreateHook(pointer,&Aggregate,(void**)&aggregate);auto enable=create==MH_OK?MH_EnableHook(pointer):create;installed=create==MH_OK&&enable==MH_OK;
    Log("VR depth-of-field hook=%d/%d exactField=%d frameSettingsSize=64 suppression=%d; F8 compares",create,enable,dof,disableDof);
    return installed;
}
void SetEyes(void* left,void* right){eyes[0]=left;eyes[1]=right;}
void Observe(void* hdCamera,void* camera){
    int eye=Eye(camera);if(!installed||eye<0)return;
    hdrptiming::PhaseScope timing(hdrptiming::Phase::DepthOfFieldHook);
    bool previous=il::failed;il::failed=false;
    auto frame=il::Call(hdCamera,"get_frameSettings");
    if (frame) {
        auto settings = il::object_unbox(frame);
        ++observed[eye];
        if (ReadFlag(settings, dof) == 1)
            ++remaining[eye];
        for (auto& effect : effects)
            if (effect.suppress && effect.enabledAtCompletion[eye] < 0)
                effect.enabledAtCompletion[eye] = ReadFlag(settings, effect.flag);
        if (lighting.available)
            gpupasstrace::SetDeferredLighting(static_cast<unsigned>(eye), LightingMode(settings));
    }
    if (GetTickCount64() >= reportAt) {
        Log("VR depth-of-field suppression=%d applied=%u/%u originallyEnabled=%u/%u completedEyeFrames=%u/%u enabledAtCompletion=%u/%u",
            disableDof, applied[0], applied[1], suppressed[0], suppressed[1], observed[0], observed[1], remaining[0], remaining[1]);
        if (lighting.available)
            Log("VR deferred lighting rasterRequested=%d patched=%u/%u", lighting.requested, lighting.changed[0], lighting.changed[1]);
        std::string effectStates;
        for (auto& effect : effects) {
            if (effect.suppress) {
                effectStates += std::string(" ") + effect.name + "=" +
                    std::to_string(effect.enabledAtCompletion[0]) + "/" +
                    std::to_string(effect.enabledAtCompletion[1]);
                effect.enabledAtCompletion.fill(-1);
            }
        }
        if (!effectStates.empty())
            Log("VR HDRP effects enabledAtCompletion%s", effectStates.c_str());
        reportAt=GetTickCount64()+5000;
        for(int i=0;i<2;++i)applied[i]=suppressed[i]=observed[i]=remaining[i]=lighting.changed[i]=0;
    }
    il::failed=previous;
}
void ToggleDepthOfField(){disableDof=!disableDof;Log("F8 VR depth-of-field suppression=%d available=%d",disableDof,installed);}

void ToggleDeferredLighting() {
    if (!installed || !lighting.available)
        return;
    if (!lighting.requested && !RasterMaterialsReady()) {
        Log("VR deferred lighting raster path unavailable after material checks");
        return;
    }
    lighting.requested = !lighting.requested;
    Log("VR deferred lighting rasterRequested=%d (Ctrl+F9 compares)", lighting.requested);
}
}
