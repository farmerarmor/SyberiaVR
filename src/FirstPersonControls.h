#pragma once
namespace fpcontrols {
bool Initialize();
void SetContext(void* view,void* player,void* camera,bool active);
void SuspendForInspection(bool suspended);
void Stabilize();
bool IsGameplayActive();
}
