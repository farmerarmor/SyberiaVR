#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vrsmask {
constexpr unsigned TileWidth = 16, TileHeight = 16;
constexpr unsigned CenterBits = 10, CenterMask = (1u << CenterBits) - 1;
constexpr unsigned EyeBit = 2 * CenterBits;
constexpr uint8_t FullRate = 0, CoarseRate = 1;

// The graphics event carries its own eye and optical center. Queued requests
// never refer to the main thread's current pose or a reused frame object.
inline int EventId(unsigned eye, float left, float right, float up, float down) {
    constexpr float halfPi = 1.57079632679f;
    if (eye > 1 || !(left > -halfPi && left < 0 && right > 0 && right < halfPi &&
                     down > -halfPi && down < 0 && up > 0 && up < halfPi))
        return -1;
    const float l = std::tan(left), r = std::tan(right);
    const float u = std::tan(up), d = std::tan(down);
    const auto x = static_cast<unsigned>(std::lround(CenterMask * (-l / (r - l))));
    const auto y = static_cast<unsigned>(std::lround(CenterMask * (u / (u - d))));
    return static_cast<int>((eye << EyeBit) | (y << CenterBits) | x);
}

inline unsigned Eye(int id) { return static_cast<unsigned>(id) >> EyeBit; }

struct Mask {
    unsigned width{}, height{}, coarse{};
    std::vector<uint8_t> tiles;
};

inline Mask Build(unsigned targetWidth, unsigned targetHeight,
                  unsigned viewWidth, unsigned viewHeight, int id) {
    if (id < 0 || Eye(id) > 1 || !viewWidth || !viewHeight ||
        targetWidth < viewWidth || targetHeight < viewHeight)
        return {};

    Mask mask;
    mask.width = (targetWidth + TileWidth - 1) / TileWidth;
    mask.height = (targetHeight + TileHeight - 1) / TileHeight;
    mask.tiles.assign(size_t(mask.width) * mask.height, FullRate);
    const float cx = float(id & CenterMask) / CenterMask;
    const float cy = float((id >> CenterBits) & CenterMask) / CenterMask;
    const float centerX = cx * viewWidth, centerY = 0.5f * viewHeight;
    const float radiusX = 0.36f * viewWidth;
    // Cover both vertical orientations of the optical center. Unity can
    // invert its render-texture projection before the OpenXR transfer.
    const float radiusY = (0.36f + std::abs(cy - 0.5f)) * viewHeight;
    for (unsigned y = 0; y * TileHeight < viewHeight; ++y) {
        const float top = float(y * TileHeight);
        const float bottom = float(std::min((y + 1) * TileHeight, viewHeight));
        const float dy = (std::clamp(centerY, top, bottom) - centerY) / radiusY;
        for (unsigned x = 0; x * TileWidth < viewWidth; ++x) {
            const float left = float(x * TileWidth);
            const float right = float(std::min((x + 1) * TileWidth, viewWidth));
            const float dx = (std::clamp(centerX, left, right) - centerX) / radiusX;
            // A tile that touches the full-rate region stays at 1x1.
            if (dx * dx + dy * dy > 1.0f) {
                mask.tiles[size_t(y) * mask.width + x] = CoarseRate;
                ++mask.coarse;
            }
        }
    }
    return mask;
}
}
