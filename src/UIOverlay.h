#pragma once
#include <cstdint>
#include "VRMath.h"
namespace ui {bool Begin(void* context,void* camera,uint64_t pair);void End();void Render(void* context,void* camera,uint64_t pair,Vec3 recenterOrigin,Quat recenterYaw);bool ToggleViewportCorrection();}
