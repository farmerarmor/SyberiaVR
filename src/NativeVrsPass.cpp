#include "NativeVrsPass.h"
#include "RenderGraphCommands.h"
#include "VrsMask.h"
#include <MinHook.h>
#include <d3d11.h>
#include <nvapi.h>
#include <wrl/client.h>
#include <atomic>
#include <new>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace nativevrs {
namespace {
using Pass = void(*)(void*, void*, void*, void*);
constexpr size_t CameraOffset = 0x38;
static_assert(vrsmask::TileWidth == NV_VARIABLE_PIXEL_SHADING_TILE_WIDTH &&
              vrsmask::TileHeight == NV_VARIABLE_PIXEL_SHADING_TILE_HEIGHT);

Pass originalPass{};
bool requestBinding{};
std::atomic<bool> requested{}, unavailable{};
thread_local const PairScope* activePair{};
thread_local int activeEvent{-1};

struct Size {
    unsigned width{}, height{};
    bool operator==(const Size&) const = default;
};

constexpr unsigned MaxArrayLayers = 2;
struct GBuffer {
    Size target{}, viewport{};
    // Zero identifies a 2D view. An array view can have just one layer.
    unsigned arrayLayers{};
    bool operator==(const GBuffer&) const = default;
};

// The eye cameras and textures persist for the OpenXR session. Publish the
// immediate context and dimensions together before queuing any graphics event.
ComPtr<ID3D11DeviceContext> contextOwner;
std::atomic<ID3D11DeviceContext*> graphicsContext{};
Size eyeSize;

// Only the ordered graphics callbacks access GPU state and the two map caches.
ComPtr<ID3D11Device> device;
bool capabilityChecked{}, bound{};
unsigned reportedSkips{};
std::atomic<uint64_t> applied[2]{};
struct EyeMap {
    GBuffer buffer{};
    int event{-1};
    ComPtr<ID3D11NvShadingRateResourceView> view;
} maps[2];

bool PrepareContext(ID3D11Texture2D* source) {
    if (graphicsContext.load(std::memory_order_relaxed))
        return true;
    if (!source)
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (!desc.Width || !desc.Height || desc.SampleDesc.Count != 1)
        return false;
    ComPtr<ID3D11Device> owner;
    source->GetDevice(&owner);
    if (!owner)
        return false;
    owner->GetImmediateContext(&contextOwner);
    if (!contextOwner)
        return false;
    eyeSize = {desc.Width, desc.Height};
    graphicsContext.store(contextOwner.Get(), std::memory_order_release);
    return true;
}

bool Supported(ID3D11DeviceContext* context) {
    if (capabilityChecked)
        return !unavailable.load(std::memory_order_relaxed);
    capabilityChecked = true;
    context->GetDevice(&device);
    NV_D3D1x_GRAPHICS_CAPS caps{};
    const auto init = NvAPI_Initialize();
    const auto status = init == NVAPI_OK && device ? NvAPI_D3D1x_GetGraphicsCapabilities(
        device.Get(), NV_D3D1x_GRAPHICS_CAPS_VER, &caps) : init;
    const bool supported = status == NVAPI_OK && caps.bVariablePixelRateShadingSupported;
    unavailable.store(!supported, std::memory_order_relaxed);
    Log("GBuffer VRS capability init=%d caps=%d supported=%d", init, status, supported);
    return supported;
}

enum class Skip : unsigned { Viewport, View, Resource, Layout, TargetCount, Extent };

bool FirstSkip(Skip reason) {
    const unsigned bit = 1u << static_cast<unsigned>(reason);
    if (reportedSkips & bit)
        return false;
    reportedSkips |= bit;
    return true;
}

bool ReadGBuffer(ID3D11DeviceContext* context, GBuffer& buffer) {
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT count = ARRAYSIZE(viewports);
    context->RSGetViewports(&count, viewports);
    const auto& viewport = viewports[0];
    constexpr float maxDimension = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (count != 1 || viewport.TopLeftX || viewport.TopLeftY ||
        !(viewport.Width >= 1 && viewport.Width <= maxDimension &&
          viewport.Height >= 1 && viewport.Height <= maxDimension) ||
        std::floor(viewport.Width) != viewport.Width || std::floor(viewport.Height) != viewport.Height) {
        if (FirstSkip(Skip::Viewport))
            Log("GBuffer VRS skipped viewport count=%u origin=(%.1f,%.1f) size=%.1fx%.1f",
                count, viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height);
        return false;
    }
    buffer.viewport = {unsigned(viewport.Width), unsigned(viewport.Height)};

    ID3D11RenderTargetView* raw[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    context->OMGetRenderTargets(ARRAYSIZE(raw), raw, nullptr);
    ComPtr<ID3D11RenderTargetView> targets[ARRAYSIZE(raw)];
    for (unsigned i = 0; i < ARRAYSIZE(raw); ++i)
        targets[i].Attach(raw[i]);

    unsigned targetCount{};
    for (const auto& target : targets) {
        if (!target)
            continue;
        D3D11_RENDER_TARGET_VIEW_DESC view{};
        target->GetDesc(&view);
        const bool plain = view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && view.Texture2D.MipSlice == 0;
        const bool array = view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY &&
            view.Texture2DArray.MipSlice == 0 && view.Texture2DArray.FirstArraySlice == 0 &&
            view.Texture2DArray.ArraySize >= 1 && view.Texture2DArray.ArraySize <= MaxArrayLayers;
        unsigned arrayLayers{};
        if (array) {
            arrayLayers = view.Texture2DArray.ArraySize;
        } else if (!plain) {
            if (FirstSkip(Skip::View))
                Log("GBuffer VRS skipped unsupported RTV slot=%u dimension=%d", targetCount, view.ViewDimension);
            return false;
        }
        ComPtr<ID3D11Resource> resource;
        target->GetResource(&resource);
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) {
            if (FirstSkip(Skip::Resource))
                Log("GBuffer VRS skipped non-2D texture at RTV slot=%u", targetCount);
            return false;
        }
        D3D11_TEXTURE2D_DESC description{};
        texture->GetDesc(&description);
        const Size dimensions{description.Width, description.Height};
        if (description.SampleDesc.Count != 1 || description.ArraySize < std::max(1u, arrayLayers) ||
            (targetCount && (dimensions != buffer.target || arrayLayers != buffer.arrayLayers))) {
            if (FirstSkip(Skip::Layout))
                Log("GBuffer VRS skipped incompatible MRT slot=%u target=%ux%u layers=%u samples=%u first=%ux%u layers=%u",
                    targetCount, dimensions.width, dimensions.height, arrayLayers, description.SampleDesc.Count,
                    buffer.target.width, buffer.target.height, buffer.arrayLayers);
            return false;
        }
        buffer.target = dimensions;
        buffer.arrayLayers = arrayLayers;
        ++targetCount;
    }
    if (targetCount < 3) {
        if (FirstSkip(Skip::TargetCount))
            Log("GBuffer VRS skipped MRT count=%u at viewport=%ux%u", targetCount,
                buffer.viewport.width, buffer.viewport.height);
        return false;
    }
    // HDRP can bind a larger pooled backing texture. Its viewport can be
    // the eye rect or the full backing extent, depending on the target bind.
    if (buffer.target.width < eyeSize.width || buffer.target.height < eyeSize.height ||
        (buffer.viewport != eyeSize && buffer.viewport != buffer.target)) {
        if (FirstSkip(Skip::Extent))
            Log("GBuffer VRS skipped extent viewport=%ux%u target=%ux%u eye=%ux%u arrayLayers=%u",
                buffer.viewport.width, buffer.viewport.height, buffer.target.width, buffer.target.height,
                eyeSize.width, eyeSize.height, buffer.arrayLayers);
        return false;
    }
    return true;
}

ID3D11NvShadingRateResourceView* GetMap(const GBuffer& buffer, int id) {
    auto& map = maps[vrsmask::Eye(id)];
    if (map.view && map.event == id && map.buffer == buffer)
        return map.view.Get();

    vrsmask::Mask mask;
    try {
        mask = vrsmask::Build(buffer.target.width, buffer.target.height,
                              buffer.viewport.width, buffer.viewport.height, id);
    } catch (const std::bad_alloc&) {
        unavailable = true;
        Log("GBuffer VRS tile allocation failed");
        return nullptr;
    }
    if (!mask.coarse)
        return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = mask.width;
    desc.Height = mask.height;
    desc.ArraySize = std::max(1u, buffer.arrayLayers);
    desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8_UINT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data[MaxArrayLayers]{};
    for (unsigned layer = 0; layer < desc.ArraySize; ++layer)
        data[layer] = {mask.tiles.data(), mask.width, 0};
    ComPtr<ID3D11Texture2D> texture;
    const auto created = device->CreateTexture2D(&desc, data, &texture);
    if (FAILED(created)) {
        unavailable = true;
        Log("GBuffer VRS tile texture creation failed hr=0x%08lx", created);
        return nullptr;
    }
    NV_D3D11_SHADING_RATE_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.version = NV_D3D11_SHADING_RATE_RESOURCE_VIEW_DESC_VER;
    viewDesc.Format = desc.Format;
    if (buffer.arrayLayers) {
        viewDesc.ViewDimension = NV_SRRV_DIMENSION_TEXTURE2DARRAY;
        viewDesc.Texture2DArray.ArraySize = buffer.arrayLayers;
    } else {
        viewDesc.ViewDimension = NV_SRRV_DIMENSION_TEXTURE2D;
    }
    ComPtr<ID3D11NvShadingRateResourceView> view;
    const auto result = NvAPI_D3D11_CreateShadingRateResourceView(
        device.Get(), texture.Get(), &viewDesc, &view);
    if (result != NVAPI_OK) {
        unavailable = true;
        Log("GBuffer VRS tile view creation failed status=%d", result);
        return nullptr;
    }
    map = {buffer, id, std::move(view)};
    Log("GBuffer VRS map eye=%u viewport=%ux%u target=%ux%u arrayLayers=%u tiles=%ux%u coarse=%u",
        vrsmask::Eye(id), buffer.viewport.width, buffer.viewport.height, buffer.target.width,
        buffer.target.height, buffer.arrayLayers, mask.width, mask.height, mask.coarse);
    return map.view.Get();
}

void Reset(ID3D11DeviceContext* context) {
    if (!bound)
        return;
    // NVAPI changes driver state outside the D3D11 command batch. Submit
    // the pass's pending draws before restoring full-rate raster shading.
    context->Flush();
    NV_D3D11_VIEWPORTS_SHADING_RATE_DESC rates{};
    rates.version = NV_D3D11_VIEWPORTS_SHADING_RATE_DESC_VER;
    const auto rateResult = NvAPI_D3D11_RSSetViewportsPixelShadingRates(context, &rates);
    const auto viewResult = NvAPI_D3D11_RSSetShadingRateResourceView(context, nullptr);
    bound = rateResult != NVAPI_OK || viewResult != NVAPI_OK;
    if (bound && !unavailable.exchange(true))
        Log("GBuffer VRS restore failed rates=%d view=%d", rateResult, viewResult);
}

void __stdcall BeginPass(int id) {
    auto context = graphicsContext.load(std::memory_order_acquire);
    if (!context)
        return;
    Reset(context);
    if (!requested.load(std::memory_order_relaxed) ||
        unavailable.load(std::memory_order_relaxed) || !Supported(context))
        return;
    GBuffer buffer;
    if (!ReadGBuffer(context, buffer))
        return;
    auto map = GetMap(buffer, id);
    if (!map)
        return;

    NV_D3D11_VIEWPORT_SHADING_RATE_DESC viewport{};
    viewport.enableVariablePixelShadingRate = true;
    for (auto& rate : viewport.shadingRateTable)
        rate = NV_PIXEL_X1_PER_RASTER_PIXEL;
    viewport.shadingRateTable[vrsmask::CoarseRate] = NV_PIXEL_X1_PER_2X2_RASTER_PIXELS;
    NV_D3D11_VIEWPORTS_SHADING_RATE_DESC rates{};
    rates.version = NV_D3D11_VIEWPORTS_SHADING_RATE_DESC_VER;
    rates.numViewports = 1;
    rates.pViewports = &viewport;

    context->Flush();
    bound = true;
    const auto viewResult = NvAPI_D3D11_RSSetShadingRateResourceView(context, map);
    const auto rateResult = viewResult == NVAPI_OK ?
        NvAPI_D3D11_RSSetViewportsPixelShadingRates(context, &rates) : viewResult;
    if (viewResult != NVAPI_OK || rateResult != NVAPI_OK) {
        Reset(context);
        unavailable = true;
        Log("GBuffer VRS apply failed rates=%d view=%d", rateResult, viewResult);
        return;
    }
    const auto eye = vrsmask::Eye(id);
    if (applied[eye].fetch_add(1, std::memory_order_relaxed) == 0)
        Log("GBuffer VRS applied on graphics thread for eye=%u", eye);
}

void __stdcall EndPass(int) { RestoreAfterPair(); }

void RenderPass(void* self, void* data, void* context, void* method) {
    auto command = activeEvent >= 0 ? rendergraph::events.CommandBuffer(context) : nullptr;
    if (command)
        rendergraph::events.Enqueue(command, &BeginPass, activeEvent);
    struct EndEvent {
        void* command;
        ~EndEvent() { if (command) rendergraph::events.Enqueue(command, &EndPass, 0); }
    } end{command};
    originalPass(self, data, context, method);
}

bool InstanceField(void* field, size_t offset, const char* type) {
    return field && !(il::field_get_flags(field) & 0x10) && il::field_get_offset(field) == offset &&
        il::Type(il::field_get_type(field)) == type;
}
}

bool Install(void* pipelineClass, void* requestClass, void* hdCameraField) {
    auto requestField = il::class_get_field_from_name(requestClass, "hdCamera");
    if (!rendergraph::events.Bind() ||
        !InstanceField(requestField, sizeof(il::Object), "UnityEngine.Rendering.HighDefinition.HDCamera") ||
        !InstanceField(hdCameraField, CameraOffset, "UnityEngine.Camera"))
        return false;

    void* iterator{};
    void* callback{};
    while (auto nested = il::class_get_nested_types(pipelineClass, &iterator)) {
        if (std::strcmp(il::class_get_name(nested), "<>c") == 0) {
            callback = il::Exact(nested, "<RenderGBuffer>b__1039_0", {
                "UnityEngine.Rendering.HighDefinition.HDRenderPipeline.GBufferPassData",
                "UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraphContext"});
            if (callback)
                break;
        }
    }
    const auto assembly = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"GameAssembly.dll"));
    auto target = il::Pointer(callback);
    constexpr unsigned char passEntry[]{0x4c, 0x89, 0x44, 0x24, 0x18, 0x53, 0x48, 0x83, 0xec, 0x50};
    if (!target || reinterpret_cast<uintptr_t>(target) != assembly + 0x1C1E470 ||
        std::memcmp(target, passEntry, sizeof(passEntry)) ||
        (il::method_get_flags(callback, nullptr) & 0x10) ||
        il::Type(il::method_get_return_type(callback)) != "System.Void")
        return false;

    const auto create = MH_CreateHook(target, &RenderPass, reinterpret_cast<void**>(&originalPass));
    const auto enable = create == MH_OK ? MH_EnableHook(target) : create;
    if (create == MH_OK && enable != MH_OK)
        MH_RemoveHook(target);
    Log("GBuffer VRS pass hook create=%d enable=%d", create, enable);
    return enable == MH_OK;
}

void SetRequestBinding(bool ready) { requestBinding = ready; }

void Toggle() {
    if (!requestBinding || unavailable.load(std::memory_order_relaxed)) {
        Log("GBuffer VRS unavailable for this renderer");
        return;
    }
    const bool enable = !requested.load(std::memory_order_relaxed);
    requested.store(enable, std::memory_order_relaxed);
    Log("GBuffer VRS requested=%d lifetime applied left=%llu right=%llu", enable,
        applied[0].load(std::memory_order_relaxed), applied[1].load(std::memory_order_relaxed));
}

void RestoreAfterPair() {
    if (auto context = graphicsContext.load(std::memory_order_acquire))
        Reset(context);
}

PairScope::PairScope(bool tracked, void* leftCamera, void* rightCamera,
                     const float (&fovs)[2][4], ID3D11Texture2D* leftTexture)
    : previous(std::exchange(activePair, nullptr)), cameras{leftCamera, rightCamera} {
    if (!tracked || !requested.load(std::memory_order_relaxed) ||
        unavailable.load(std::memory_order_relaxed))
        return;
    for (unsigned eye = 0; eye < 2; ++eye)
        events[eye] = vrsmask::EventId(eye, fovs[eye][0], fovs[eye][1], fovs[eye][2], fovs[eye][3]);
    if (events[0] >= 0 && events[1] >= 0 && PrepareContext(leftTexture))
        activePair = this;
}

PairScope::~PairScope() { activePair = previous; }

RequestScope::RequestScope(void* request) : previous(std::exchange(activeEvent, -1)) {
    if (!activePair || !request)
        return;
    auto hdCamera = rendergraph::ReferenceAt(request, 0);
    auto camera = hdCamera ? rendergraph::ReferenceAt(hdCamera, CameraOffset) : nullptr;
    for (unsigned eye = 0; eye < 2; ++eye) {
        if (camera == activePair->cameras[eye]) {
            activeEvent = activePair->events[eye];
            break;
        }
    }
}

RequestScope::~RequestScope() { activeEvent = previous; }
}
