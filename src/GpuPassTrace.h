#pragma once
#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace gpupasstrace {
enum class DeferredLighting { Unknown, Compute, Raster, Untiled };
bool Install(void* requestClass, void* hdCameraField);
void EnableRequests(bool requestHookReady);
void BindDevice(ID3D11Device* device, ID3D11DeviceContext* context);

class PairScope {
    bool active{};
public:
    PairScope(uint64_t pair, bool stereo, void* left, void* right, int desktopCameras);
    ~PairScope();
    void Publish();
    PairScope(const PairScope&) = delete;
    PairScope& operator=(const PairScope&) = delete;
};

class RequestScope {
    int previous{};
public:
    explicit RequestScope(void* request);
    ~RequestScope();
    RequestScope(const RequestScope&) = delete;
    RequestScope& operator=(const RequestScope&) = delete;
};

void MarkRendered(uint32_t pair);
void SetDeferredLighting(unsigned eye, DeferredLighting mode);
void BeginTransfer(uint64_t pair);
void Finish(uint64_t pair, bool valid);
void Poll();
}
