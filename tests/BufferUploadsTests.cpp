// Exercise the production handoff and pool with a native-layout fixture.
// The hardware option uses the same renderer and byte checks without Unity/XR.
#include "../src/BufferUploads.cpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using namespace bufferuploads;

struct NativeBuffer {
    std::byte header[GpuBufferOffset]{};
    ID3D11Buffer* gpu{};
    std::byte gap[StagingOffset - GpuBufferOffset - sizeof(void*)]{};
    ID3D11Buffer* staging{};
    void* mapped{};
    LONG64 offset{-1};
};
static_assert(offsetof(NativeBuffer, gpu) == GpuBufferOffset);
static_assert(offsetof(NativeBuffer, staging) == StagingOffset);
static_assert(offsetof(NativeBuffer, mapped) == MappedBaseOffset);
static_assert(offsetof(NativeBuffer, offset) == WriteOffset);

ComPtr<ID3D11Device> testDevice;
ComPtr<ID3D11DeviceContext> testContext;
ID3D11DeviceContext* nativeContext{};
unsigned nativeEnds{};

void* NativeBegin(void* owner, uint64_t offset) {
    auto& buffer = *static_cast<NativeBuffer*>(owner);
    auto* base = InterlockedExchangePointer(&buffer.mapped, nullptr);
    assert(base && buffer.offset == -1);
    InterlockedExchange64(&buffer.offset, static_cast<LONG64>(offset));
    return static_cast<char*>(base) + offset;
}

void NativeEnd(void* owner, uint64_t bytes) {
    auto& buffer = *static_cast<NativeBuffer*>(owner);
    assert(!buffer.mapped && buffer.offset >= 0);
    testContext->Unmap(buffer.staging, 0);
    const UINT offset = static_cast<UINT>(InterlockedExchange64(&buffer.offset, -1));
    if (bytes) {
        const D3D11_BOX box{offset, 0, 0, offset + static_cast<UINT>(bytes), 1, 1};
        testContext->CopySubresourceRegion(buffer.gpu, 0, offset, 0, 0, buffer.staging, 0, &box);
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    assert(SUCCEEDED(testContext->Map(buffer.staging, 0, D3D11_MAP_READ_WRITE, 0, &mapped)));
    InterlockedExchangePointer(&buffer.mapped, mapped.pData);
    ++nativeEnds;
}

ComPtr<ID3D11Buffer> MakeBuffer(const D3D11_BUFFER_DESC& desc, const void* initial = nullptr) {
    D3D11_SUBRESOURCE_DATA data{initial, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    assert(SUCCEEDED(testDevice->CreateBuffer(&desc, initial ? &data : nullptr, &buffer)));
    return buffer;
}

struct Fixture {
    std::vector<uint8_t> expected;
    ComPtr<ID3D11Buffer> gpu, staging, readback;
    NativeBuffer owner;

    Fixture(UINT width, bool dynamic) : expected(width, 0x31) {
        D3D11_BUFFER_DESC gpuDesc{};
        gpuDesc.ByteWidth = width;
        gpuDesc.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
        gpuDesc.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
        gpuDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        gpuDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        gpu = MakeBuffer(gpuDesc, expected.data());

        D3D11_BUFFER_DESC stageDesc{};
        stageDesc.ByteWidth = width;
        stageDesc.Usage = D3D11_USAGE_STAGING;
        stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        staging = MakeBuffer(stageDesc);
        assert(Eligible(gpuDesc, stageDesc, width));
        assert(!Eligible(gpuDesc, stageDesc, uint64_t(width) + 1));
        stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        readback = MakeBuffer(stageDesc);
        assert(!Eligible(gpuDesc, stageDesc, 0));

        D3D11_MAPPED_SUBRESOURCE map{};
        assert(SUCCEEDED(testContext->Map(staging.Get(), 0, D3D11_MAP_READ_WRITE, 0, &map)));
        owner.gpu = gpu.Get();
        owner.staging = staging.Get();
        owner.mapped = map.pData;
    }

    ~Fixture() { testContext->Unmap(staging.Get(), 0); }

    void WriteBytes(UINT offset, UINT bytes, uint8_t value) {
        auto* destination = Begin(&owner, offset);
        assert(destination);
        if (bytes) {
            std::memset(destination, value, bytes);
            std::memset(expected.data() + offset, value, bytes);
        }
    }

    void Verify() {
        assert(owner.mapped && owner.offset == -1);
        testContext->CopyResource(readback.Get(), gpu.Get());
        D3D11_MAPPED_SUBRESOURCE data{};
        assert(SUCCEEDED(testContext->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &data)));
        assert(!std::memcmp(data.pData, expected.data(), expected.size()));
        testContext->Unmap(readback.Get(), 0);
    }
};

double Measure(Fixture& fixture, uint8_t value) {
    std::array<double, 128> times;
    const auto width = static_cast<UINT>(fixture.expected.size());
    for (unsigned i = 0; i < times.size(); ++i) {
        constexpr UINT bytes = 4096;
        const UINT offset = i + 1 == times.size() ? width - bytes : i * 512 % (width - bytes);
        fixture.WriteBytes(offset, bytes, static_cast<uint8_t>(value + i));
        const auto start = std::chrono::steady_clock::now();
        End(&fixture.owner, bytes);
        times[i] = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        // Reuse Unity's mapped CPU memory before the helper slot retires.
        std::memset(static_cast<char*>(fixture.owner.mapped) + offset, 0xEF, bytes);
    }
    fixture.Verify();
    std::sort(times.begin(), times.end());
    return times[times.size() / 2];
}

void CheckModeTransitions(Fixture& fixture) {
    const auto before = pooled.load();
    std::thread job([&] { fixture.WriteBytes(128, 128, 0x55); });
    job.join();
    End(&fixture.owner, 128);
    assert(pooled.load() == before + 1);
    fixture.Verify();

    fixture.WriteBytes(256, 128, 0x66);
    Toggle();
    Toggle();
    const auto nativeBefore = nativeEnds;
    End(&fixture.owner, 128);
    assert(nativeEnds == nativeBefore + 1);
    fixture.Verify();

    const auto width = static_cast<UINT>(fixture.expected.size());
    fixture.WriteBytes(width, 0, 0);
    End(&fixture.owner, 0);
    assert(pooled.load() == before + 2);
    fixture.Verify();
}
}

int main(int argc, char** argv) {
    const bool hardware = argc == 2 && std::string_view(argv[1]) == "--hardware";
    modulePath = std::filesystem::current_path() / L"BufferUploadsTests.exe";
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &testDevice, nullptr, &testContext)));
    assert(bufferuploads::CreatePool(testDevice.Get()));
    nativeContext = testContext.Get();
    bufferuploads::context = nativeContext;
    bufferuploads::unityContext = &nativeContext;
    bufferuploads::graphicsThread = GetCurrentThreadId();
    bufferuploads::originalBegin = &NativeBegin;
    bufferuploads::originalEnd = &NativeEnd;
    bufferuploads::ready = true;

    for (bool dynamic : {false, true}) {
        Fixture fixture(dynamic ? PoolCapacity : 64 * 1024, dynamic);
        const auto baseline = Measure(fixture, 0x13);
        const auto count = pooled.load();
        Toggle();
        const auto candidate = Measure(fixture, 0x33);
        const auto skippedMaps = pooled.load() - count;
        assert(skippedMaps > 0);
        CheckModeTransitions(fixture);
        Toggle();
        std::printf("%s buffer bytes=%zu pooled=%llu/128 median End CPU us native=%.2f candidate=%.2f\n",
            dynamic ? "dynamic" : "default", fixture.expected.size(), skippedMaps, baseline, candidate);
    }
    assert(SUCCEEDED(testDevice->GetDeviceRemovedReason()));
}
