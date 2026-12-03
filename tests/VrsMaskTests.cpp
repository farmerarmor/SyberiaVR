#include "VrsMask.h"
#include <cassert>
#include <limits>

int main() {
    const auto left = vrsmask::EventId(0, -0.62f, 0.86f, 0.77f, -0.64f);
    const auto right = vrsmask::EventId(1, -0.86f, 0.62f, 0.77f, -0.64f);
    assert(left >= 0 && right >= 0 && vrsmask::Eye(left) == 0 && vrsmask::Eye(right) == 1);
    assert((left & vrsmask::CenterMask) < vrsmask::CenterMask / 2);
    assert((right & vrsmask::CenterMask) > vrsmask::CenterMask / 2);
    assert(vrsmask::EventId(1, -0.8f, 0.8f, 0.6f, std::numeric_limits<float>::quiet_NaN()) < 0);
    assert(vrsmask::EventId(2, -0.8f, 0.8f, 0.6f, -0.6f) < 0);
    assert(vrsmask::Build(320, 242, 321, 241, left).tiles.empty());

    constexpr unsigned width = 4033, height = 4771, viewWidth = 4000, viewHeight = 4768;
    const auto mask = vrsmask::Build(width, height, viewWidth, viewHeight, left);
    assert(mask.width == 253 && mask.height == 299);
    assert(mask.coarse > 0 && mask.coarse < mask.tiles.size());
    const auto tile = [&mask](unsigned x, unsigned y) {
        return mask.tiles[(y / vrsmask::TileHeight) * mask.width + x / vrsmask::TileWidth];
    };
    assert(tile(0, 0) == vrsmask::CoarseRate);
    assert(tile(width - 1, height - 1) == vrsmask::FullRate);
    const auto cx = unsigned(float(left & vrsmask::CenterMask) * viewWidth / vrsmask::CenterMask);
    const auto cy = unsigned(float((left >> vrsmask::CenterBits) & vrsmask::CenterMask) *
        viewHeight / vrsmask::CenterMask);
    assert(tile(cx, cy) == vrsmask::FullRate);
    assert(tile(cx, viewHeight - cy) == vrsmask::FullRate);
    const auto edgeOfCenter = unsigned(float(cx) + 0.36f * viewWidth);
    assert(tile(edgeOfCenter, viewHeight / 2) == vrsmask::FullRate);
    assert(tile(edgeOfCenter + 2 * vrsmask::TileWidth, viewHeight / 2) == vrsmask::CoarseRate);
    assert(std::count(mask.tiles.begin(), mask.tiles.end(), vrsmask::CoarseRate) == mask.coarse);
}
