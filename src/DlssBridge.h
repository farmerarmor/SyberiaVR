#pragma once
#include <array>
#include <cstdint>

struct ID3D11Texture2D;

namespace dlss {
struct EyeCamera {
    void* camera{};
    void* additionalData{};
};

bool Install();
void Toggle();
void CyclePreset();
void QueueInitialize(ID3D11Texture2D* target, void (*issueEvent)(void*, int));
void Invalidate();
void ObserveCamera(void* source, uint64_t generation, uint64_t level);
bool PairSucceeded(uint32_t pair);
void Report();

class Scope {
    bool applied{};

public:
    Scope(void* pipeline, const std::array<EyeCamera, 2>& eyes, uint32_t pair);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
}
