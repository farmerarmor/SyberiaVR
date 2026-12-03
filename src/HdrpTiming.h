#pragma once
#include "FrameTrace.h"
#include <windows.h>
#include <utility>

namespace hdrptiming {
using Phase = frametrace::HdrpPhase;

constexpr uint64_t Bit(Phase phase) {
    return uint64_t{1} << static_cast<size_t>(phase);
}

class Accounting {
    frametrace::HdrpProfile& profile;
    Phase current{Phase::Count};
    int64_t since{};

    void SwitchTo(Phase next, int64_t now) {
        if (current != Phase::Count)
            profile.phases[static_cast<size_t>(current)].ticks += now - since;
        current = next;
        since = now;
    }

public:
    explicit Accounting(frametrace::HdrpProfile& result) : profile(result) {}

    Phase Enter(Phase phase, int64_t now) {
        const auto previous = current;
        SwitchTo(phase, now);
        ++profile.phases[static_cast<size_t>(phase)].calls;
        return previous;
    }

    void Leave(Phase previous, int64_t now) {
        SwitchTo(previous, now);
    }
};

inline thread_local Accounting* active{};
inline std::atomic<uint64_t> bindings{};

inline int64_t Timestamp() {
    LARGE_INTEGER time{};
    QueryPerformanceCounter(&time);
    return time.QuadPart;
}

class FrameScope {
    frametrace::HdrpProfile& result;
    Accounting accounting;
    Accounting* previous{};
    ULONG64 cyclesBefore{};
    bool haveCycles{};

public:
    FrameScope(frametrace::HdrpProfile& output, bool recording)
        : result(output), accounting(output) {
        result.bindingMask = recording ? bindings.load(std::memory_order_acquire) : 0;
        if (result.bindingMask) {
            haveCycles = QueryThreadCycleTime(GetCurrentThread(), &cyclesBefore) != FALSE;
            previous = std::exchange(active, &accounting);
        }
    }

    ~FrameScope() {
        if (!result.bindingMask)
            return;
        active = previous;
        ULONG64 cyclesAfter{};
        if (haveCycles && QueryThreadCycleTime(GetCurrentThread(), &cyclesAfter) &&
            cyclesAfter >= cyclesBefore)
            result.threadCycles = cyclesAfter - cyclesBefore;
    }

    FrameScope(const FrameScope&) = delete;
    FrameScope& operator=(const FrameScope&) = delete;
};

// A child phase pauses its parent. The resulting times can be added without
// counting Render Graph calls or Unity submission twice inside a request.
class PhaseScope {
    Accounting* recording{active};
    Phase previous{Phase::Count};

public:
    explicit PhaseScope(Phase phase) {
        if (recording)
            previous = recording->Enter(phase, Timestamp());
    }

    ~PhaseScope() {
        if (recording)
            recording->Leave(previous, Timestamp());
    }

    PhaseScope(const PhaseScope&) = delete;
    PhaseScope& operator=(const PhaseScope&) = delete;
};

bool Install(void* pipelineClass, void* requestClass, void* contextClass,
             bool depthOfFieldHook, bool recordPhases);
}
