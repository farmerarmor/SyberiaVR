#include "../src/GpuPassTrace.cpp"
#include <cassert>

namespace {
using namespace gpupasstrace;

void WaitForSample(ID3D11DeviceContext* immediate) {
    // The fixture has no Present or OpenXR submission to flush its work.
    // Production Poll uses only D3D11_ASYNC_GETDATA_DONOTFLUSH.
    immediate->Flush();
    const auto deadline = GetTickCount64() + 2000;
    do {
        Poll();
        if (state == State::Idle)
            return;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    assert(false && "query interval did not retire");
}
}

int main() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &immediate)));
    modulePath = std::filesystem::current_path() / L"GpuPassTraceTests.exe";
    BindDevice(device.Get(), immediate.Get());
    assert(deviceReady.load());
    EnableRequests(true);
    int left{}, right{};
    unsigned decoded{};

    {
        PairScope miss(PairInterval - 1, true, &left, &right, 0);
        assert(!recordPair && !queuedPair.load());
    }
    {
        PairScope sample(PairInterval, true, &left, &right, 0);
        assert(recordPair && queuedPair.load() == PairInterval);
        assert(!DecodeEvent(EventId(PairInterval - 1, 0), decoded));
        assert(!DecodeEvent(EventId(PairInterval, MaxPasses), decoded));

        alignas(void*) char camera[CameraOffset + sizeof(void*)]{};
        void* identity = &right;
        std::memcpy(camera + CameraOffset, &identity, sizeof(identity));
        void* request = camera;
        {
            RequestScope scope(&request);
            assert(requestEye == 1);
            RequestScope nested(nullptr);
            assert(requestEye == -1);
        }
        assert(requestEye == -1);
        SetDeferredLighting(0, DeferredLighting::Compute);
        SetDeferredLighting(1, DeferredLighting::Raster);
        assert(captured.lighting[0] == DeferredLighting::Compute &&
               captured.lighting[1] == DeferredLighting::Raster);

        // A command buffer can lose a marker. Keep usable spans from both eyes.
        captured.count = 3;
        captured.eyes = 3;
        for (unsigned i = 1; i < captured.count; ++i) {
            std::snprintf(captured.labels[i].name.data(), captured.labels[i].name.size(), "GBuffer");
            captured.labels[i].eye = i - 1;
            BeginPass(EventId(PairInterval, i));
            EndPass(EventId(PairInterval, i));
        }
        sample.Publish();
        MarkRendered(PairInterval - 1);
        assert(!rendered);
        MarkRendered(PairInterval);
        BeginTransfer(PairInterval);
        Finish(PairInterval, true);
        assert(keep && state == State::Submitted);
    }
    WaitForSample(immediate.Get());
    assert(!queuedPair.load() && !publishedPair.load());

    {
        constexpr uint64_t pair = 2 * PairInterval;
        PairScope sample(pair, true, &left, &right, 0);
        captured.count = 1;
        BeginPass(EventId(pair, 0));
        sample.Publish();
        Finish(pair + 1, true);
        assert(!keep && state == State::Submitted);
    }
    WaitForSample(immediate.Get());
    assert(!queuedPair.load());
}
