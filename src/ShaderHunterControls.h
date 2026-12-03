#pragma once
#include "ShaderHunterProtocol.h"
#include <algorithm>

namespace syberia::hunter {
inline bool Compatible(const Shared* data) {
    return data && data->magic == Magic && (data->version == 1 || data->version == Version) &&
        data->capacity == Capacity && data->count.load(std::memory_order_acquire) <= Capacity;
}
inline Entry* ShaderEntries(Shared* data) {
    if (!Compatible(data)) return nullptr;
    auto offset = data->version == 1 ? size_t(80) : offsetof(Shared, entries);
    return reinterpret_cast<Entry*>(reinterpret_cast<unsigned char*>(data) + offset);
}
inline uint32_t ResetUses(Shared* data) {
    auto entries = ShaderEntries(data);
    if (!entries) return 0;
    auto count = std::min(data->count.load(std::memory_order_acquire), Capacity);
    for (uint32_t i = 0; i < count; ++i) entries[i].uses.store(0, std::memory_order_relaxed);
    return count;
}

// The initial key-down is handled immediately by WM_HOTKEY. Polling only emits
// subsequent steps, and never catches up in a burst after the UI was busy.
struct KeyRepeat {
    static constexpr uint64_t Interval = 500;
    unsigned action{};
    uint64_t due{};
    void Begin(unsigned value, uint64_t now) { action = value; due = now + Interval; }
    void Stop() { action = 0; due = 0; }
    unsigned Poll(uint64_t now, bool down) {
        if (!action) return 0;
        if (!down) { Stop(); return 0; }
        if (now < due) return 0;
        due = now + Interval;
        return action;
    }
};
}
