#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace syberia::hunter {
constexpr uint32_t Magic=0x37324853,Version=2,Capacity=32768;
enum Stage:uint32_t {VS,PS,CS,GS,HS,DS,StageCount};
inline const char* StageName(uint32_t stage){static const char* names[]={"VS","PS","CS","GS","HS","DS"};return stage<StageCount?names[stage]:"?";}
struct alignas(8) Entry {
    uint32_t id{},stage{};uint64_t pointer{},hash{};uint32_t byteSize{},hasBytecode{};
    std::atomic<uint32_t> disabled{},saved{};
    std::atomic<uint64_t> binds{},uses{},skipped{};
};
struct Shared {
    uint32_t magic{},version{},gamePid{},capacity{};
    std::atomic<uint32_t> count{},disabledCount{},flagRequest{},overflow{};
    std::atomic<uint64_t> leaseUntil{},draws{},dispatches{},skippedDraws{},skippedDispatches{};
    std::atomic<uint32_t> activation{},flagsSaved{};
    uint64_t startedTick{};
    std::atomic<uint32_t> earlyDevices{},creationFailures{};
    Entry entries[Capacity]{};
};
static_assert(sizeof(Entry)==64);
static_assert(offsetof(Shared,activation)==72&&offsetof(Shared,entries)==96);
static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<uint32_t>::is_always_lock_free);
}
