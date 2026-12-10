#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

class Watchdog
{
public:
    class Scope
    {
    public:
        Scope(Watchdog* watchdog, std::string_view caseName, std::string_view stageName)
            : m_Watchdog(watchdog)
        {
            if (m_Watchdog) m_Watchdog->Begin(caseName, stageName);
        }

        ~Scope()
        {
            if (m_Watchdog) m_Watchdog->End();
        }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        Watchdog* m_Watchdog = nullptr;
    };

    explicit Watchdog(uint32_t timeoutMs);
    ~Watchdog();

    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    void Begin(std::string_view caseName, std::string_view stageName);
    void SetStage(std::string_view stageName);
    void End();
    void Stop();

private:
    void Loop();

    uint32_t m_TimeoutMs = 0;
    std::chrono::milliseconds m_Timeout{ 0 };
    std::chrono::milliseconds m_PollInterval{ 50 };

    std::mutex m_Mutex;
    std::condition_variable m_Cv;
    bool m_Stop = false;
    bool m_Active = false;
    std::chrono::steady_clock::time_point m_Deadline{};
    std::string m_CaseName;
    std::string m_StageName;

    std::thread m_Thread;
};
