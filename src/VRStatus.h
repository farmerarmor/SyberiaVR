#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace vrstatus {
constexpr uint32_t Width = 512, Height = 112;

struct Message {
    uint64_t generation{};
    std::array<wchar_t, 48> title{};
    std::array<wchar_t, 96> detail{};
};

void Show(const wchar_t* title, const wchar_t* detail);
bool ReadActive(uint64_t uploadedGeneration, Message& out);
bool Draw(const Message& message, std::vector<uint32_t>& pixels);
}
