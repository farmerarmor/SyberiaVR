#pragma once
#include <cstdint>
struct PairStamp {uint64_t pair{},unityFrame{};uint32_t eyes{};};
inline bool CompletePair(const PairStamp& expected,const PairStamp& published,uint64_t completedRenderPair){
    return expected.pair&&expected.pair==published.pair&&expected.unityFrame==published.unityFrame&&published.eyes==3&&completedRenderPair==expected.pair;
}
