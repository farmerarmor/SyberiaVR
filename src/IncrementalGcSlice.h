#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace incrementalgc {
enum class Work { None, Step, StartEarly, MeasuredEarly, PeriodicFull };

constexpr uint64_t MaximumFullStartBudgetNs = 4'000'000;

inline uint64_t FullMarkBudgetNs(uint64_t slotNs) {
    // The native full-collection start reclaims blocks and clears marks before
    // it starts the mark timer. Reserve part of the slot for that work.
    constexpr uint64_t preparationNs = 800'000;
    constexpr uint64_t minimumMarkNs = 1'200'000;
    return slotNs >= preparationNs + minimumMarkNs ? slotNs - preparationNs : 0;
}

class PartialPauseHistory {
    struct Sample { uint64_t durationNs{}, completedAtMs{}; };
    std::array<Sample, 5> samples{};
    size_t next{};

public:
    void Record(uint64_t durationNs, uint64_t nowMs) {
        samples[next] = {durationNs, nowMs};
        next = (next + 1) % samples.size();
    }

    bool Fits(uint64_t budgetNs, uint64_t nowMs) const {
        std::array<uint64_t, 5> recent{};
        size_t count{};
        for (const auto& sample : samples) {
            if (sample.durationNs && nowMs - sample.completedAtMs <= 2000)
                recent[count++] = sample.durationNs;
        }
        if (count < 3) return false;
        std::sort(recent.begin(), recent.begin() + count);
        return recent[count / 2] <= budgetNs;
    }
};

struct Api {
    bool (*incremental)(){};
    uint64_t (*read)(){};
    void (*write)(uint64_t){};

    explicit operator bool() const {
        return incremental && read && write;
    }
};

class Scope {
    const Api& api;
    uint64_t original{}, applied{};

public:
    Scope(const Api& bindings, uint64_t requested) : api(bindings) {
        if (!requested || !api || !api.incremental())
            return;
        const auto current = api.read();
        if (requested >= current)
            return;
        api.write(requested);
        if (api.read() == requested) {
            original = current;
            applied = requested;
        }
    }

    ~Scope() {
        if (applied && api.read() == applied)
            api.write(original);
    }

    uint64_t AppliedNanoseconds() const { return applied; }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

inline uint64_t BeforeWaitBudgetNs(uint64_t requestedNs, int64_t periodNs,
                                   int64_t previousWaitNs, int64_t sinceWakeNs,
                                   bool startEarly = false, int64_t reserveOverrideNs = 0) {
    if (periodNs <= 0 || previousWaitNs <= 0 || previousWaitNs >= periodNs || sinceWakeNs < 0)
        return 0;

    const auto estimatedSlack = std::min(periodNs - sinceWakeNs, previousWaitNs);
    auto reserve = std::max<int64_t>(startEarly ? 3'000'000 : 2'000'000, periodNs / 4);
    if (startEarly && reserveOverrideNs > 0)
        reserve = std::max(reserveOverrideNs, periodNs / 6);
    if (estimatedSlack <= reserve)
        return 0;
    const auto availableNs = static_cast<uint64_t>(estimatedSlack - reserve);
    return std::min(requestedNs, startEarly ? availableNs : availableNs / 2);
}

inline uint64_t MeasuredBeforeWaitBudgetNs(uint64_t requestedNs, int64_t periodNs, int64_t sinceWakeNs) {
    constexpr int64_t wakeMarginNs = 300'000;
    if (periodNs <= wakeMarginNs || sinceWakeNs < 0 || sinceWakeNs >= periodNs - wakeMarginNs)
        return 0;
    return std::min(requestedNs, static_cast<uint64_t>(periodNs - sinceWakeNs - wakeMarginNs));
}
}
