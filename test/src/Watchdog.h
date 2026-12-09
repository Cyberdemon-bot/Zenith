#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

class Watchdog
{
public:
    explicit Watchdog(uint32_t timeoutMs);
    ~Watchdog();

    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    void Begin(const char* caseName, const char* stageName);
    void SetStage(const char* stageName);
    void End();
    void Stop();

private:
    void Loop();
    static uint64_t NowNs();

    uint32_t m_TimeoutMs = 0;
    uint64_t m_TimeoutNs = 0;
    std::atomic<uint64_t> m_DeadlineNs{ 0 };
    std::atomic<const char*> m_CaseName{ nullptr };
    std::atomic<const char*> m_StageName{ nullptr };

    std::mutex m_Mutex;
    std::condition_variable m_Cv;
    bool m_Stop = false;
    std::thread m_Thread;
};
