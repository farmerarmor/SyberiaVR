#pragma once
namespace firstperson {
void Initialize();
void Toggle(const char* source="F5");
void Update(bool stereoActive);
bool BeginBodyRender();
void EndBodyRender();
}
