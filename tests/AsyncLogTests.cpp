#include "../src/Log.cpp"
#include <cassert>
#include <chrono>
#include <fstream>
#include <iterator>
#include <semaphore>
#include <string>
#include <thread>

int main() {
    LogWriter log;
    log.path = std::filesystem::current_path() /
        (L"AsyncLogFixture-" + std::to_wstring(GetCurrentProcessId()) + L".log");
    log.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    assert(log.wake);
    writer.store(&log);

    // Simulate a writer held in filesystem I/O after removing its batch.
    std::binary_semaphore stalled{0}, resume{0}, producerDone{0};
    const auto firstThread = GetCurrentThreadId();
    Log("before slow write");
    std::thread consumer([&] {
        assert(WaitForSingleObject(log.wake, 1000) == WAIT_OBJECT_0);
        const auto first = log.queue.Take();
        stalled.release();
        resume.acquire();
        assert(first.find("] before slow write\n") != std::string_view::npos);
        assert(first.find(" tid=" + std::to_string(firstThread) + "]") != std::string_view::npos);
        WriteBatch(log);
    });
    assert(stalled.try_acquire_for(std::chrono::seconds(1)));

    std::thread producer([&] {
        Log("frame %u with %ls", 72u, L"two eyes");
        const std::string longMessage(3000, 'x');
        Log("%s", longMessage.c_str());
        for (int i = 0; i < 64; ++i) Log("%s", longMessage.c_str());
        producerDone.release();
    });
    const bool finishedWhileBlocked = producerDone.try_acquire_for(std::chrono::seconds(1));
    resume.release();
    producer.join();
    consumer.join();
    assert(finishedWhileBlocked);
    assert(WaitForSingleObject(log.wake, 0) == WAIT_OBJECT_0);

    Log("logging resumes after a full queue");
    WriteBatch(log);
    {
        std::ifstream input(log.path, std::ios::binary);
        const std::string contents((std::istreambuf_iterator<char>(input)), {});
        const auto marker = contents.find("] frame 72 with two eyes\n");
        const auto overflow = contents.find("] Log queue dropped ");
        const auto recovered = contents.find("] logging resumes after a full queue\n");
        assert(marker != std::string::npos && overflow > marker && overflow < recovered);
        assert(recovered != std::string::npos && contents.back() == '\n');
        assert(contents.find(std::string(3000, 'x')) == std::string::npos);
    }
    writer.store(nullptr);
    CloseHandle(log.wake);
    std::filesystem::remove(log.path);

    const auto folder = log.path.parent_path() / log.path.stem();
    std::filesystem::create_directory(folder);
    modulePath = folder / L"Fixture.dll";
    assert(StartLogWriter());
    Log("production writer startup");
    bool written = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!written && std::chrono::steady_clock::now() < deadline) {
        {
            std::ifstream input(folder / L"SyberiaVR.log");
            std::string line;
            written = std::getline(input, line) && line.ends_with("] production writer startup");
        }
        if (!written) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(written);
    std::filesystem::remove(folder / L"SyberiaVR.log");
    std::filesystem::remove(folder);
}
