#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
namespace shadowcull {
// Audited Syberia Unity 2022.3 value sizes, excluding the boxed header.
inline constexpr size_t ParameterSize=1584,PropertyOffset=440,PropertySize=992;
inline bool CopyGeometry(void* parameters,size_t bytes,const void* shared,size_t sharedBytes){
    if(!parameters||!shared||bytes!=ParameterSize||sharedBytes!=ParameterSize)return false;
    auto dst=(uint8_t*)parameters+PropertyOffset;auto src=(const uint8_t*)shared+PropertyOffset;
    uint32_t rendererCount{},cameraType{};uint8_t identity[12];
    memcpy(&rendererCount,dst+624,4);memcpy(identity,dst+968,12);memcpy(&cameraType,dst+980,4);
    memcpy(dst,src,PropertySize);
    memcpy(dst+624,&rendererCount,4);memcpy(dst+968,identity,12);memcpy(dst+980,&cameraType,4);return true;
}
}
