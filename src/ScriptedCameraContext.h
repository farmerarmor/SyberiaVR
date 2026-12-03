#pragma once

namespace scriptedcamera {
void Initialize();
// Read native scripted ownership; never change movement preventers or camera pose.
bool Active(void* player);
}
