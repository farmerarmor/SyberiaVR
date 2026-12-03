#pragma once
#include "ShadowProperties.h"
#include <array>

namespace worldcull {
using Parameters = std::array<uint8_t, shadowcull::ParameterSize>;
using Results = std::array<void*, 2>;

// Unboxed ScriptableCullingParameters fields in the supported Unity player.
inline constexpr size_t Orthographic = 0, Lod = 4, LodPosition = 8, Planes = 32, PlaneCount = 192;
inline constexpr size_t Mask = 196, SceneMask = 200, ViewId = 208, LayerDistances = 216, CullMatrix = 348;
inline constexpr size_t Origin = 412, ShadowDistance = 424, Options = 432;
inline constexpr size_t MaximumLights = 1572;
inline constexpr size_t CameraId = shadowcull::PropertyOffset + 976;
inline constexpr uint32_t OcclusionCull = 1u << 1, Stereo = 1u << 4;
inline constexpr size_t SixPlanes = 6 * 16;

template<class T>
T Read(const void* parameters, size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(parameters) + offset, sizeof(T));
    return value;
}

inline bool SameFrustum(const uint8_t* a, const uint8_t* b) {
    return Read<uint32_t>(a, PlaneCount) == 6 && Read<uint32_t>(b, PlaneCount) == 6 &&
        !std::memcmp(a + Planes, b + Planes, SixPlanes) && !std::memcmp(a + CullMatrix, b + CullMatrix, 64);
}

inline bool BuildParameters(const uint8_t* eye, const Parameters& shared, Parameters& output) {
    auto options = Read<uint32_t>(eye, Options);
    if (Read<uint32_t>(eye, Orthographic) || (options & Stereo) ||
        Read<uint32_t>(eye, PlaneCount) != 6 || Read<uint32_t>(shared.data(), PlaneCount) != 6)
        return false;

    std::memcpy(output.data(), eye, output.size());
    std::memcpy(output.data() + LodPosition, shared.data() + LodPosition, 12);
    std::memcpy(output.data() + Planes, shared.data() + Planes, SixPlanes);
    std::memcpy(output.data() + CullMatrix, shared.data() + CullMatrix, 64 + 12);
    // Baked occlusion from a central point can hide a renderer visible from
    // either eye. The conservative shared result uses the union frustum alone.
    options &= ~OcclusionCull;
    std::memcpy(output.data() + Options, &options, sizeof(options));
    return true;
}

inline bool SamePolicy(const Parameters& left, const Parameters& right) {
    const auto a = left.data(), b = right.data();
    const auto leftView = Read<uint64_t>(a, ViewId), rightView = Read<uint64_t>(b, ViewId);
    // Unity's ordinary non-XR views store the unsigned camera IDs here. A
    // divergent view ID can only be shared when both IDs identify their eye.
    const bool sameView = leftView == rightView ||
        (leftView && rightView && leftView == Read<uint32_t>(a, CameraId) &&
            rightView == Read<uint32_t>(b, CameraId));
    // The shared CameraProperties can still differ in native per-camera
    // filtering. Only the two Eye Camera instance IDs are expected to differ.
    constexpr auto afterId = CameraId + sizeof(int);
    constexpr auto propertiesEnd = shadowcull::PropertyOffset + shadowcull::PropertySize;
    return sameView && !std::memcmp(a + Lod, b + Lod, Planes - Lod) &&
        !std::memcmp(a + Mask, b + Mask, ViewId - Mask) &&
        !std::memcmp(a + LayerDistances, b + LayerDistances, CullMatrix - LayerDistances) &&
        !std::memcmp(a + ShadowDistance, b + ShadowDistance, CameraId - ShadowDistance) &&
        !std::memcmp(a + afterId, b + afterId, propertiesEnd - afterId) &&
        !std::memcmp(a + MaximumLights, b + MaximumLights, 4) &&
        a[MaximumLights + 4] == b[MaximumLights + 4] &&
        !std::memcmp(a + MaximumLights + 8, b + MaximumLights + 8, 4);
}

class FrameResult {
    Parameters policy{};
    Results results{};
    void* context{};
    int eye{-1};

public:
    void Reset() { eye = -1; }

    void Record(int sourceEye, void* renderContext, const Parameters& parameters, const Results& culling) {
        if (eye >= 0 || !renderContext || !culling[0] || !culling[1]) return;
        eye = sourceEye;
        context = renderContext;
        policy = parameters;
        results = culling;
    }

    const Results* Reuse(int requestedEye, void* renderContext, const Parameters& parameters) const {
        if (eye < 0 || requestedEye == eye || context != renderContext || !SamePolicy(policy, parameters))
            return nullptr;
        return &results;
    }
};
}
