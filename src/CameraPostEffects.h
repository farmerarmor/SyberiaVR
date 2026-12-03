#pragma once
namespace postfx {
bool Install();
void SetEyes(void* left,void* right);
void Observe(void* hdCamera,void* camera);
void ToggleDepthOfField();
void ToggleDeferredLighting();
}
