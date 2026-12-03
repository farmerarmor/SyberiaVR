#include "BufferUploads.h"
#include "Log.h"
#include <MinHook.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace bufferuploads {
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT PoolCapacity = 4 * 1024 * 1024;
constexpr size_t GpuBufferOffset = 0x40, StagingOffset = 0x58;
constexpr size_t MappedBaseOffset = 0x60, WriteOffset = 0x68;

struct Write {
    void* owner{};
    ID3D11Buffer* gpu{};
    ID3D11Buffer* staging{};
    void* mappedBase{};
    uint64_t offset{}, remaining{}, mode{};
};

// A Unity job thread can begin a write that the graphics worker ends.
// Publish the handoff without extending the native resource lifetime.
SRWLOCK writesLock = SRWLOCK_INIT;
std::array<Write, 128> writes;

bool Store(const Write& write) {
    AcquireSRWLockExclusive(&writesLock);
    Write* empty{};
    for (auto& entry : writes) {
        if (entry.owner == write.owner) {
            empty = &entry;
            break;
        }
        if (!entry.owner && !empty)
            empty = &entry;
    }
    if (empty)
        *empty = write;
    ReleaseSRWLockExclusive(&writesLock);
    return empty != nullptr;
}

Write Take(void* owner) {
    Write result;
    AcquireSRWLockExclusive(&writesLock);
    for (auto& entry : writes) {
        if (entry.owner == owner) {
            result = entry;
            entry = {};
            break;
        }
    }
    ReleaseSRWLockExclusive(&writesLock);
    return result;
}

struct Slot {
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11Query> complete;
    bool inUse{};
};
std::array<Slot, 8> slots;
unsigned nextSlot{};
ID3D11DeviceContext* context{};
ID3D11DeviceContext** unityContext{};
DWORD graphicsThread{};
bool attempted{};
std::atomic<bool> ready{};
// Odd values enable pooling. Each change invalidates in-flight handoffs.
std::atomic<uint64_t> mode{};
std::atomic<uint64_t> observed{}, pooled{}, bytesPooled{}, fallbacks{}, handoffFull{}, busy{}, mapDeclines{};
void* (*originalBegin)(void*, uint64_t){};
void (*originalEnd)(void*, uint64_t){};

template<class T> T& Field(void* owner, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<char*>(owner) + offset);
}

bool Eligible(const D3D11_BUFFER_DESC& gpu, const D3D11_BUFFER_DESC& staging, uint64_t offset) {
    const bool supportedGpu = (gpu.Usage == D3D11_USAGE_DEFAULT && !gpu.CPUAccessFlags) ||
        (gpu.Usage == D3D11_USAGE_DYNAMIC && gpu.CPUAccessFlags == D3D11_CPU_ACCESS_WRITE &&
         !(gpu.BindFlags & D3D11_BIND_UNORDERED_ACCESS));
    return supportedGpu && gpu.ByteWidth && gpu.ByteWidth <= PoolCapacity && offset <= gpu.ByteWidth &&
        (gpu.BindFlags & D3D11_BIND_SHADER_RESOURCE) &&
        !(gpu.BindFlags & (D3D11_BIND_CONSTANT_BUFFER | D3D11_BIND_DEPTH_STENCIL)) &&
        staging.ByteWidth == gpu.ByteWidth && staging.Usage == D3D11_USAGE_STAGING &&
        !staging.BindFlags && !staging.MiscFlags &&
        staging.CPUAccessFlags == (D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE);
}

bool CreatePool(ID3D11Device* device) {
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = PoolCapacity;
    buffer.Usage = D3D11_USAGE_STAGING;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    const D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    for (auto& slot : slots) {
        if (FAILED(device->CreateBuffer(&buffer, nullptr, &slot.buffer)) ||
            FAILED(device->CreateQuery(&query, &slot.complete))) {
            slots = {};
            return false;
        }
    }
    return true;
}

bool Copy(const Write& write, UINT bytes) {
    if (!bytes)
        return true;
    const auto offset = static_cast<UINT>(write.offset);
    for (unsigned i = 0; i < slots.size(); ++i) {
        const auto index = (nextSlot + i) % slots.size();
        auto& slot = slots[index];
        if (slot.inUse) {
            BOOL done{};
            if (context->GetData(slot.complete.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || !done)
                continue;
            slot.inUse = false;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(slot.buffer.Get(), 0, D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
            ++mapDeclines;
            continue;
        }
        std::memcpy(static_cast<char*>(mapped.pData) + offset,
                    static_cast<const char*>(write.mappedBase) + offset, bytes);
        context->Unmap(slot.buffer.Get(), 0);
        const D3D11_BOX box{offset, 0, 0, offset + bytes, 1, 1};
        context->CopySubresourceRegion(write.gpu, 0, offset, 0, 0, slot.buffer.Get(), 0, &box);
        context->End(slot.complete.Get());
        slot.inUse = true;
        nextSlot = (index + 1) % slots.size();
        return true;
    }
    ++busy;
    return false;
}

void* Begin(void* owner, uint64_t offset) {
    const auto currentMode = mode.load(std::memory_order_acquire);
    if (!(currentMode & 1) || !owner)
        return originalBegin(owner, offset);
    auto gpu = Field<ID3D11Buffer*>(owner, GpuBufferOffset);
    auto staging = Field<ID3D11Buffer*>(owner, StagingOffset);
    auto& nativeBase = Field<void*>(owner, MappedBaseOffset);
    auto base = InterlockedCompareExchangePointer(&nativeBase, nullptr, nullptr);
    auto result = originalBegin(owner, offset);
    if (!staging || !gpu || !base || !result || offset > PoolCapacity ||
        reinterpret_cast<uintptr_t>(result) - reinterpret_cast<uintptr_t>(base) != offset ||
        nativeBase || Field<uint64_t>(owner, WriteOffset) != offset)
        return result;

    D3D11_BUFFER_DESC gpuDesc{}, stagingDesc{};
    gpu->GetDesc(&gpuDesc);
    staging->GetDesc(&stagingDesc);
    if (Eligible(gpuDesc, stagingDesc, offset)) {
        ++observed;
        const Write write{owner, gpu, staging, base, offset, gpuDesc.ByteWidth - offset, currentMode};
        if (!Store(write))
            ++handoffFull;
    } else {
        Take(owner);
    }
    return result;
}

void End(void* owner, uint64_t bytes) {
    const auto currentMode = mode.load(std::memory_order_acquire);
    if (!(currentMode & 1) || !owner || !Field<ID3D11Buffer*>(owner, StagingOffset)) {
        originalEnd(owner, bytes);
        return;
    }
    const auto write = Take(owner);
    const bool valid = write.owner && write.mode == currentMode && bytes <= write.remaining &&
        GetCurrentThreadId() == graphicsThread && *unityContext == context &&
        Field<ID3D11Buffer*>(owner, GpuBufferOffset) == write.gpu &&
        Field<ID3D11Buffer*>(owner, StagingOffset) == write.staging &&
        !Field<void*>(owner, MappedBaseOffset) && Field<uint64_t>(owner, WriteOffset) == write.offset;
    if (!valid || !Copy(write, static_cast<UINT>(bytes))) {
        if (write.owner)
            ++fallbacks;
        originalEnd(owner, bytes);
        return;
    }

    // Native End publishes an unlocked offset and a writable staging address.
    // The copy above uses our staging slot, so Unity's CPU mapping stays live.
    InterlockedExchange64(&Field<LONG64>(owner, WriteOffset), -1);
    InterlockedExchangePointer(&Field<void*>(owner, MappedBaseOffset), write.mappedBase);
    ++pooled;
    bytesPooled += bytes;
}
}

void Install(ID3D11Device* device, ID3D11DeviceContext* supplied) {
    if (attempted)
        return;
    attempted = true;
    const auto ini = modulePath.parent_path() / L"SyberiaVR.ini";
    const int requested = GetPrivateProfileIntW(L"Performance", L"AsyncBufferUploads", -1, ini.c_str());
    if (requested < 0 || !device || !supplied || supplied->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    auto unity = reinterpret_cast<unsigned char*>(GetModuleHandleW(L"UnityPlayer.dll"));
    if (!unity)
        return;

    // Syberia's exact Unity 2022.3.62f2 player. End uses the immediate context
    // at 0x1D02840 for Unmap, CopySubresourceRegion and blocking Map(READ_WRITE).
    constexpr unsigned char beginEntry[]{0x40, 0x53, 0x48, 0x81, 0xec, 0xa0, 0x02, 0, 0,
        0x33, 0xdb, 0x44, 0x8b, 0xc3, 0x4c, 0x87, 0x41, 0x60};
    constexpr unsigned char endEntry[]{0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x81, 0xec,
        0x80, 0, 0, 0, 0x48, 0x83, 0x79, 0x40, 0};
    auto begin = unity + 0x90D9D0;
    auto end = unity + 0x90D870;
    auto nativeContext = reinterpret_cast<ID3D11DeviceContext**>(unity + 0x1D02840);
    if (std::memcmp(begin, beginEntry, sizeof(beginEntry)) || std::memcmp(end, endEntry, sizeof(endEntry)) ||
        *nativeContext != supplied) {
        Log("Async buffer uploads unavailable after Unity binding checks");
        return;
    }
    if (!CreatePool(device)) {
        Log("Async buffer uploads unavailable after staging pool allocation");
        return;
    }

    context = supplied;
    unityContext = nativeContext;
    graphicsThread = GetCurrentThreadId();
    const auto beginCreate = MH_CreateHook(begin, &Begin, reinterpret_cast<void**>(&originalBegin));
    const auto endCreate = MH_CreateHook(end, &End, reinterpret_cast<void**>(&originalEnd));
    const auto beginEnable = beginCreate == MH_OK && endCreate == MH_OK ? MH_EnableHook(begin) : MH_ERROR_NOT_CREATED;
    const auto endEnable = beginEnable == MH_OK ? MH_EnableHook(end) : MH_ERROR_NOT_CREATED;
    const bool installed = endEnable == MH_OK;
    if (!installed) {
        if (beginCreate == MH_OK) MH_RemoveHook(begin);
        if (endCreate == MH_OK) MH_RemoveHook(end);
        slots = {};
    }
    if (installed && requested)
        mode.store(1, std::memory_order_release);
    ready.store(installed, std::memory_order_release);
    Log("Async buffer uploads ready=%d enabled=%d hooks=%d/%d,%d/%d graphicsThread=%lu",
        installed, installed && requested, beginCreate, beginEnable, endCreate, endEnable, graphicsThread);
}

void Toggle() {
    if (!ready.load(std::memory_order_acquire))
        return;
    const auto next = mode.fetch_add(1, std::memory_order_acq_rel) + 1;
    AcquireSRWLockExclusive(&writesLock);
    writes = {};
    ReleaseSRWLockExclusive(&writesLock);
    Log("Async buffer uploads enabled=%d (Ctrl+F7 compares)", int(next & 1));
}

void Report() {
    if (!ready.load(std::memory_order_relaxed))
        return;
    Log("Async buffer uploads enabled=%d observed=%llu pooled=%llu bytes=%llu fallback=%llu handoffFull=%llu poolBusy=%llu mapDeclines=%llu",
        int(mode.load(std::memory_order_relaxed) & 1), observed.load(std::memory_order_relaxed),
        pooled.load(std::memory_order_relaxed), bytesPooled.load(std::memory_order_relaxed),
        fallbacks.load(std::memory_order_relaxed), handoffFull.load(std::memory_order_relaxed),
        busy.load(std::memory_order_relaxed), mapDeclines.load(std::memory_order_relaxed));
}
}
