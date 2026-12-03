#include "VRStatus.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace vrstatus {
namespace {
constexpr uint64_t LifetimeMs = 3200;
std::mutex messageMutex;
Message current;
std::atomic<uint64_t> expires{};
std::atomic<uint64_t> generation{};
}

void Show(const wchar_t* title, const wchar_t* detail) {
    std::lock_guard lock(messageMutex);
    wcsncpy_s(current.title.data(), current.title.size(), title, _TRUNCATE);
    wcsncpy_s(current.detail.data(), current.detail.size(), detail, _TRUNCATE);
    ++current.generation;
    generation.store(current.generation, std::memory_order_release);
    expires.store(GetTickCount64() + LifetimeMs, std::memory_order_release);
}

bool ReadActive(uint64_t uploadedGeneration, Message& out) {
    auto deadline = expires.load(std::memory_order_acquire);
    if (!deadline)
        return false;
    if (GetTickCount64() >= deadline) {
        expires.compare_exchange_strong(deadline, 0, std::memory_order_relaxed);
        return false;
    }
    if (generation.load(std::memory_order_acquire) != uploadedGeneration) {
        std::lock_guard lock(messageMutex);
        out = current;
    }
    return true;
}

bool Draw(const Message& message, std::vector<uint32_t>& pixels) {
    auto dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = Width;
    info.bmiHeader.biHeight = -static_cast<LONG>(Height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits{};
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) {
        DeleteDC(dc);
        return false;
    }
    auto oldBitmap = SelectObject(dc, bitmap);
    auto* begin = static_cast<uint32_t*>(bits);
    std::fill_n(begin, Width * Height, 0xff181818);
    SetBkMode(dc, TRANSPARENT);
    const auto drawLine = [&](const wchar_t* text, RECT area, int size, int weight, BYTE shade) {
        auto font = CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if (!font)
            return false;
        auto oldFont = SelectObject(dc, font);
        SetTextColor(dc, RGB(shade, shade, shade));
        const int height = DrawTextW(dc, text, -1, &area,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, oldFont);
        DeleteObject(font);
        return height != 0;
    };
    const bool drawn = drawLine(message.title.data(), {14, 10, Width - 14, 58}, 37, FW_SEMIBOLD, 246) &&
        drawLine(message.detail.data(), {14, 59, Width - 14, Height - 10}, 25, FW_NORMAL, 205);
    GdiFlush();
    if (drawn) {
        pixels.resize(Width * Height);
        for (size_t index = 0; index < pixels.size(); ++index)
            pixels[index] = begin[index] | 0xff000000u;
    }
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return drawn;
}
}
