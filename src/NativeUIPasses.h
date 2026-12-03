#pragma once
#include "UISizing.h"
#include <cstdint>
namespace nativeui {
bool Install();
void SetEyes(void* left,void* right);
void Begin(void* source,void* target,uisizing::Size size,uisizing::Rect restore,uint64_t pair);
void End();
void Toggle();
void ToggleGameplayMarkers();
bool GameplayMarkersInEyes();
}
