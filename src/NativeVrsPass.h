#pragma once

struct ID3D11Texture2D;

namespace nativevrs {
bool Install(void* pipelineClass, void* requestClass, void* hdCameraField);
void SetRequestBinding(bool ready);
void Toggle();
void RestoreAfterPair();

class PairScope {
    const PairScope* previous{};
    void* cameras[2]{};
    int events[2]{};
    friend class RequestScope;

public:
    PairScope(bool tracked, void* leftCamera, void* rightCamera,
              const float (&fovs)[2][4], ID3D11Texture2D* leftTexture);
    ~PairScope();
    PairScope(const PairScope&) = delete;
    PairScope& operator=(const PairScope&) = delete;
};

class RequestScope {
    int previous{};

public:
    explicit RequestScope(void* request);
    ~RequestScope();
    RequestScope(const RequestScope&) = delete;
    RequestScope& operator=(const RequestScope&) = delete;
};
}
