#pragma once
#include "StickClickEdges.h"
#include <cstdint>
namespace gamepadkeys {
bool Initialize();
Clicks Poll(uint64_t unityFrame);
}
