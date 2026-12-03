#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <filesystem>
#include <vector>
#include "nvsdk_ngx.h"

namespace dlss {
struct Input {
    ID3D11Texture2D *color{}, *depth{}, *motion{}, *output{}, *bias{};
    uint32_t width{}, height{}, outWidth{}, outHeight{};
    float jitterX{}, jitterY{}, preExposure = 1, frameMs = 11.111f;
    bool reset{};
    int quality = 2;
};
// Render-thread owned. Each eye has its own NGX handle, parameters and retained
// inputs. Completed configurations survive toggles; nothing retires mid-frame.
class Runtime {
    template <class T> using Com = Microsoft::WRL::ComPtr<T>;
    struct Eye {
        NVSDK_NGX_Handle* feature{};
        NVSDK_NGX_Parameter* params{};
        uint32_t w{}, h{}, ow{}, oh{};
        int mode = 2;
        uint64_t evaluations{};
        Com<ID3D11Texture2D> color, depth, motion, output, bias;
    };
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext1> context;
    Com<ID3DDeviceContextState> privateState;
    NVSDK_NGX_Parameter* capabilities{};
    bool initialized{};
    std::filesystem::path directory;
    std::vector<Eye> eyes[2];
    Eye* Feature(int eye, const Input& input);

  public:
    bool Initialize(ID3D11Device* device, const std::filesystem::path& directory);
    float OptimalScale(int quality, uint32_t outWidth, uint32_t outHeight);
    bool Evaluate(int eye, const Input& input);
    // Call only after the owner has stopped submitting work (offline fixture).
    bool Shutdown();
    uint64_t Evaluations(int eye) const;
};
} // namespace dlss
