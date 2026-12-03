#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <cstddef>

// CPU arms before queuing either eye. The graphics thread completes eyes and
// consumes at the existing pair marker. Unknown IDs are native (non-DLSS) pairs.
// A busy slot cannot be overwritten while old GPU work remains outstanding.
template <std::size_t Capacity = 16> class DlssCompletionGate {
    static constexpr uint64_t Failed = 4, Armed = 8, Retired = 16;
    struct Slot {
        std::atomic<uint64_t> state{};
    };
    std::array<Slot, Capacity> slots;

  public:
    bool Arm(uint32_t pair) {
        auto& atom = slots[pair % Capacity].state;
        auto old = atom.load();
        for (;;) {
            if ((old & Armed) && !(old & Retired))
                return false;
            auto next = (uint64_t(pair) << 32) | Armed;
            if (atom.compare_exchange_weak(old, next))
                return true;
        }
    }
    bool Complete(uint32_t pair, int eye, bool success) {
        if (eye < 0 || eye > 1)
            return false;
        auto& atom = slots[pair % Capacity].state;
        auto old = atom.load();
        for (;;) {
            if (uint32_t(old >> 32) != pair || !(old & Armed) || (old & Retired))
                return false;
            auto bit = uint64_t(1) << eye;
            auto next = old | bit;
            if (!success || (old & bit))
                next |= Failed;
            if (atom.compare_exchange_weak(old, next))
                return true;
        }
    }
    bool Consume(uint32_t pair) {
        auto& atom = slots[pair % Capacity].state;
        auto old = atom.load();
        for (;;) {
            if (uint32_t(old >> 32) != pair || !(old & Armed))
                return true;
            if (old & Retired)
                return false;
            auto next = old | Retired;
            bool ready = (old & 3) == 3 && !(old & Failed);
            if (atom.compare_exchange_weak(old, next))
                return ready;
        }
    }
};
