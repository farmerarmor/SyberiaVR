#pragma once
#include <d3d11.h>
#include <dxgi.h>
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include "PairGate.h"
#include "FrameTrace.h"
#include "IncrementalGcSlice.h"
namespace xr {
struct Frame {
    uint64_t id{}, unityFrame{};
    XrTime time{};
    XrDuration period{};
    int64_t eventWaitTicks{}, runtimeWaitTicks{}, readyTicks{}, beginQpc{}, displayQpc{};
    uint64_t beforeWaitGcBudgetNs{};
    int64_t beforeWaitGcTicks{};
    incrementalgc::Work beforeWaitGcWork{};
    bool render{}, stableCadence{}, steadyWait{}, beforeWaitGcEnabled{};
    XrView views[2]{{XR_TYPE_VIEW},{XR_TYPE_VIEW}};
};
struct BeforeWaitGc {
    uint64_t targetNs{};
    incrementalgc::Work (*step)(uint64_t){};
    bool startEarly{};
    int64_t reserveOverrideNs{};
    incrementalgc::Work (*measuredStep)(uint64_t){};
    incrementalgc::Work (*periodicFullStep)(uint64_t){};
};
struct UIPlacement {XrPosef pose{};XrExtent2Df size{};bool valid{};};
bool InstallPresentHook();
bool Begin(Frame& frame, BeforeWaitGc collection = {});
bool BeginDiagnostic(const Frame& frame);
bool GraphicsReady();
uint32_t Width();uint32_t Height();
void Publish(ID3D11Texture2D* left,ID3D11Texture2D* right,const PairStamp& stamp,bool mirrorDesktop=false,const frametrace::Times& times={});
int64_t TraceTimestamp();
bool MirrorAvailable();
void PublishUI(ID3D11Texture2D* texture,uint64_t pair,const UIPlacement& placement);
void MarkRendered(uint32_t pair);
void SetMenu(bool visible);
void Recenter();
void RequestCapture();
}
