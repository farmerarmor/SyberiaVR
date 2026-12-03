#include "Log.h"
#include <array>
#include <atomic>
#include <cstring>
#include <new>
#include <string_view>
#include <utility>

namespace {
// One writer takes the whole buffer by swapping indices. A stalled file write
// cannot hold the queue lock or stop a producer. The producer drops on contention
// or overflow to keep logging out of the frame's wait dependencies.
class LogQueue {
    struct Batch {
        std::array<char, 64 * 1024> bytes;
        size_t used{};
    };
    Batch batches[2]{};
    unsigned pending{};
    SRWLOCK lock = SRWLOCK_INIT;
    std::atomic<unsigned> dropped{};

public:
    bool Push(std::string_view entry) {
        if (!TryAcquireSRWLockExclusive(&lock)) {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        auto& batch = batches[pending];
        bool wake = false;
        if (entry.size() <= batch.bytes.size() - batch.used) {
            wake = batch.used == 0;
            std::memcpy(batch.bytes.data() + batch.used, entry.data(), entry.size());
            batch.used += entry.size();
        } else {
            dropped.fetch_add(1, std::memory_order_relaxed);
        }
        ReleaseSRWLockExclusive(&lock);
        return wake;
    }

    // The returned view belongs to the writer until the next Take.
    std::string_view Take() {
        AcquireSRWLockExclusive(&lock);
        const auto& batch = batches[pending];
        pending ^= 1;
        batches[pending].used = 0;
        ReleaseSRWLockExclusive(&lock);
        return {batch.bytes.data(), batch.used};
    }

    unsigned TakeDropped() { return dropped.exchange(0, std::memory_order_relaxed); }
};

struct LogWriter {
    HANDLE wake{};
    std::filesystem::path path;
    LogQueue queue;
};
std::atomic<LogWriter*> writer{};

void WriteBatch(LogWriter& log) {
    const auto batch = log.queue.Take();
    const auto dropped = log.queue.TakeDropped();
    if (batch.empty() && !dropped) return;

    FILE* file{};
    if (_wfopen_s(&file, log.path.c_str(), L"ab")) return;
    std::fwrite(batch.data(), 1, batch.size(), file);
    if (dropped)
        std::fprintf(file, "[%llu tid=%lu] Log queue dropped %u records\n",
                     GetTickCount64(), GetCurrentThreadId(), dropped);
    std::fclose(file);
}

DWORD WINAPI WriteLogs(void* context) {
    auto& log = *static_cast<LogWriter*>(context);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (WaitForSingleObject(log.wake, INFINITE) == WAIT_OBJECT_0) {
        Sleep(20); // Batch adjacent diagnostics from the same frame.
        WriteBatch(log);
    }
    return 0;
}
}

bool StartLogWriter() {
    // Bootstrap calls once before installing hooks. The writer and hooks share
    // the lifetime of the game process.
    auto path = modulePath.parent_path() / L"SyberiaVR.log";
    auto log = new (std::nothrow) LogWriter{nullptr, std::move(path), {}};
    if (!log) return false;
    log->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE thread = log->wake ? CreateThread(nullptr, 0, WriteLogs, log, 0, nullptr) : nullptr;
    if (!thread) {
        if (log->wake) CloseHandle(log->wake);
        delete log;
        return false;
    }
    CloseHandle(thread);
    writer.store(log, std::memory_order_release);
    return true;
}

void Log(const char* format, ...) {
    auto* log = writer.load(std::memory_order_acquire);
    if (!log) return;
    char entry[2048];
    const auto prefix = std::snprintf(entry, sizeof(entry), "[%llu tid=%lu] ",
                                      GetTickCount64(), GetCurrentThreadId());
    if (prefix < 0 || static_cast<size_t>(prefix) >= sizeof(entry) - 1) return;
    const auto capacity = sizeof(entry) - static_cast<size_t>(prefix) - 1;
    va_list args;
    va_start(args, format);
    const auto count = std::vsnprintf(entry + prefix, capacity, format, args);
    va_end(args);
    if (count < 0) return;
    const auto chars = static_cast<size_t>(count);
    const auto end = static_cast<size_t>(prefix) + (chars < capacity ? chars : capacity - 1);
    entry[end] = '\n';
    if (log->queue.Push({entry, end + 1})) SetEvent(log->wake);
}
