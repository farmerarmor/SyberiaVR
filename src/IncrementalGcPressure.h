#pragma once
#include "IncrementalGcSlice.h"
#include <bit>
#include <windows.h>

namespace incrementalgc {
constexpr uint64_t MinimumSchedulingSliceNs = 2'500'000;
constexpr uint64_t MinimumShortSliceNs = 1'500'000;
constexpr uint64_t MaximumEarlyAllocationBytes = 1'572'864;
constexpr uint64_t MaximumMeasuredLeadBytes = 3 * 1024 * 1024;

struct RecentCollection {
    uint64_t durationNs{}, completedAtMs{}, generation{};

    bool Fits(uint64_t budgetNs, uint64_t nowMs) const {
        return durationNs && nowMs - completedAtMs <= 1500 && budgetNs >= MinimumShortSliceNs &&
            durationNs <= budgetNs - 200'000;
    }
};

struct Pressure {
    uint64_t generation{}, allocationBytes{}, thresholdBytes{};
    bool stepDue{};
    bool partialStart{}, untimedFinish{}, periodicFullStart{};

    Work Choose(uint64_t lastEarlyGeneration) const {
        if (stepDue || (thresholdBytes && allocationBytes >= thresholdBytes))
            return Work::Step;
        if (!generation || generation == lastEarlyGeneration || !thresholdBytes)
            return Work::None;
        const auto lead = std::min(thresholdBytes / 8, MaximumEarlyAllocationBytes);
        return thresholdBytes - allocationBytes <= lead ? Work::StartEarly : Work::None;
    }

    bool InEarlyStartWindow(uint64_t lastEarlyGeneration) const {
        if (stepDue || !generation || generation == lastEarlyGeneration || !thresholdBytes)
            return false;
        const auto lead = std::min(thresholdBytes / 4, MaximumMeasuredLeadBytes);
        return allocationBytes >= thresholdBytes - lead;
    }

    bool CanStartMeasured(uint64_t lastEarlyGeneration) const {
        return partialStart && InEarlyStartWindow(lastEarlyGeneration);
    }

    bool CanStartPeriodicFull(uint64_t lastEarlyGeneration) const {
        return periodicFullStart && InEarlyStartWindow(lastEarlyGeneration);
    }
};

inline uint64_t AdjustedAllocationBytes(uint64_t allocated, uint64_t dropped, uint64_t freed,
                                        uint64_t finalizerFreed, uint64_t finalized,
                                        uint64_t unmanaged, uint64_t previousUnmanaged) {
    // Match the collector's signed clamps while preserving its word-sized arithmetic.
    const auto adjusted = std::bit_cast<int64_t>(allocated + dropped - freed + finalizerFreed
                                                 - unmanaged + previousUnmanaged);
    const auto clamped = std::min(adjusted, std::bit_cast<int64_t>(allocated));
    const auto withFinalizers = std::bit_cast<int64_t>(static_cast<uint64_t>(clamped) + finalized);
    return static_cast<uint64_t>(std::max(withFinalizers, static_cast<int64_t>(allocated >> 3)));
}

class PressureReader {
    // IL2CPP collector data referenced by GameAssembly+0x3EEEC0 and +0x3E34A0.
    // The launcher also verifies the full SHA-256 before loading the mod.
    static constexpr uintptr_t HeapTrigger = 0x2E5AE98, PriorUnmanaged = 0x2E71F00;
    static constexpr uintptr_t MarkAttemptsLimit = 0x2E5AEA4, FullCycleInterval = 0x2E5B128;
    static constexpr uintptr_t NeedFullCycle = 0x2E71EE0, MarkAttempts = 0x2E71EF8, PartialCycles = 0x2E71F1C;
    static constexpr uintptr_t StartRequested = 0x2E71F08, ManualMode = 0x2E71F0C;
    static constexpr uintptr_t Generation = 0x2E724B0, Unmanaged = 0x2E72528;
    static constexpr uintptr_t MarkState = 0x2E72594, Threshold = 0x2E72720, ThresholdGeneration = 0x2E72728;
    static constexpr uintptr_t HeapSize = 0x2E73F40, Allocated = 0x2E73F80, Dropped = 0x2E73F88;
    static constexpr uintptr_t Finalized = 0x2E73F90, Freed = 0x2E73F98, FinalizerFreed = 0x2E73FA0;
    uintptr_t base{};

    template<class T> T Read(uintptr_t rva) const {
        return *reinterpret_cast<const volatile T*>(base + rva);
    }

public:
    bool Bind(HMODULE assembly) {
        base = 0;
        if (!assembly)
            return false;
        const auto image = reinterpret_cast<uintptr_t>(assembly);
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 4096)
            return false;
        const auto pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
        if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp != 0x6941875A ||
            pe->OptionalHeader.SizeOfImage != 0x33AE000)
            return false;
        MEMORY_BASIC_INFORMATION data{};
        if (!VirtualQuery(reinterpret_cast<const void*>(image + HeapTrigger), &data, sizeof(data)) ||
            data.AllocationBase != assembly || data.State != MEM_COMMIT ||
            !(data.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) || (data.Protect & PAGE_GUARD) ||
            image + FinalizerFreed + sizeof(uint64_t) > reinterpret_cast<uintptr_t>(data.BaseAddress) + data.RegionSize)
            return false;
        base = image;
        return true;
    }

    Pressure Snapshot() const {
        const auto generation = Read<uint64_t>(Generation);
        const auto marking = Read<uint32_t>(MarkState);
        const auto requested = Read<uint32_t>(StartRequested);
        Pressure pressure{generation};
        const bool heapPressure = Read<uint64_t>(HeapSize) >= Read<uint64_t>(HeapTrigger);
        pressure.stepDue = marking || requested || heapPressure;
        if (!pressure.stepDue && !Read<uint32_t>(NeedFullCycle)) {
            const auto cycleCount = Read<int32_t>(PartialCycles);
            const auto interval = Read<int32_t>(FullCycleInterval);
            pressure.partialStart = cycleCount < interval;
            pressure.periodicFullStart = interval > 0 && cycleCount >= interval;
        }
        // After the timed mark attempts are exhausted this path finishes
        // marking with the collector's never-stop callback.
        pressure.untimedFinish = marking && Read<int32_t>(MarkAttempts) >= Read<int32_t>(MarkAttemptsLimit);
        if (!pressure.stepDue && generation == Read<uint64_t>(ThresholdGeneration)) {
            pressure.thresholdBytes = Read<uint64_t>(Threshold);
            pressure.allocationBytes = AdjustedAllocationBytes(
                Read<uint64_t>(Allocated), Read<uint64_t>(Dropped), Read<uint64_t>(Freed),
                Read<uint64_t>(FinalizerFreed), Read<uint64_t>(Finalized),
                Read<uint64_t>(Unmanaged), Read<uint64_t>(PriorUnmanaged));
        }
        // This unlocked observation is a scheduling hint. The exports do the
        // actual collector work under its native lock.
        if (Read<uint32_t>(ManualMode) || generation != Read<uint64_t>(Generation) ||
            marking != Read<uint32_t>(MarkState) || requested != Read<uint32_t>(StartRequested))
            return {};
        return pressure;
    }

    uint64_t FinishedGeneration(uint64_t previous) const {
        const auto current = Read<uint64_t>(Generation);
        return current != previous && !Read<uint32_t>(MarkState) && current == Read<uint64_t>(Generation)
            ? current : 0;
    }
};
}
