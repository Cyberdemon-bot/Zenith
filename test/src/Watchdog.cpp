#include "Watchdog.h"
#include "Diff.h"

#include <chrono>
#include <cstdlib>
#include <iostream>

Watchdog::Watchdog(uint32_t timeoutMs)
    : m_TimeoutMs(timeoutMs),
      m_TimeoutNs(static_cast<uint64_t>(timeoutMs) * 1'000'000ULL)
{
    if (m_TimeoutMs > 0)
        m_Thread = std::thread(&Watchdog::Loop, this);
}

Watchdog::~Watchdog()
{
    Stop();
}

void Watchdog::Begin(const char* caseName, const char* stageName)
{
    if (m_TimeoutNs == 0) return;
    m_CaseName.store(caseName, std::memory_order_relaxed);
    m_StageName.store(stageName, std::memory_order_relaxed);
    m_DeadlineNs.store(NowNs() + m_TimeoutNs, std::memory_order_release);
}

void Watchdog::SetStage(const char* stageName)
{
    if (m_TimeoutNs == 0) return;
    m_StageName.store(stageName, std::memory_order_relaxed);
    m_DeadlineNs.store(NowNs() + m_TimeoutNs, std::memory_order_release);
}

void Watchdog::End()
{
    if (m_TimeoutNs == 0) return;
    m_DeadlineNs.store(0, std::memory_order_release);
}

void Watchdog::Stop()
{
    if (!m_Thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stop = true;
    }
    m_Cv.notify_one();
    m_Thread.join();
}

uint64_t Watchdog::NowNs()
{
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

void Watchdog::Loop()
{
    std::unique_lock<std::mutex> lock(m_Mutex);
    while (!m_Stop)
    {
        if (m_Cv.wait_for(lock, std::chrono::milliseconds(50), [this] { return m_Stop; }))
            return;

        uint64_t deadline = m_DeadlineNs.load(std::memory_order_acquire);
        if (deadline != 0 && NowNs() >= deadline)
        {
            const char* caseName = m_CaseName.load(std::memory_order_relaxed);
            const char* stageName = m_StageName.load(std::memory_order_relaxed);
            std::cout << Diff::Paint("31", "[TIMEOUT]") << "  "
                      << (caseName ? caseName : "<unknown>")
                      << "  (exceeded " << m_TimeoutMs
                      << "ms in stage: " << (stageName ? stageName : "<unknown>") << ")\n";
            std::cout.flush();
            std::cerr.flush();
            std::_Exit(1);
        }
    }
}
