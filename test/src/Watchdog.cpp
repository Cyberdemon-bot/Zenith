#include "Watchdog.h"
#include "Diff.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

Watchdog::Watchdog(uint32_t timeoutMs)
    : m_TimeoutMs(timeoutMs),
      m_Timeout(timeoutMs),
      m_PollInterval(std::min<uint32_t>(50, std::max<uint32_t>(1, timeoutMs / 4)))
{
    if (m_TimeoutMs > 0)
        m_Thread = std::thread(&Watchdog::Loop, this);
}

Watchdog::~Watchdog()
{
    Stop();
}

void Watchdog::Begin(std::string_view caseName, std::string_view stageName)
{
    if (m_TimeoutMs == 0) return;
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_CaseName.assign(caseName);
    m_StageName.assign(stageName);
    m_Deadline = std::chrono::steady_clock::now() + m_Timeout;
    m_Active = true;
}

void Watchdog::SetStage(std::string_view stageName)
{
    if (m_TimeoutMs == 0) return;
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_StageName.assign(stageName);
    m_Deadline = std::chrono::steady_clock::now() + m_Timeout;
}

void Watchdog::End()
{
    if (m_TimeoutMs == 0) return;
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Active = false;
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

void Watchdog::Loop()
{
    std::unique_lock<std::mutex> lock(m_Mutex);
    while (!m_Stop)
    {
        if (m_Cv.wait_for(lock, m_PollInterval, [this] { return m_Stop; }))
            return;

        if (m_Active && std::chrono::steady_clock::now() >= m_Deadline)
        {
            std::cout.flush();
            std::cerr << Diff::Paint("31", "[TIMEOUT]") << "  "
                      << (m_CaseName.empty() ? "<unknown>" : m_CaseName)
                      << "  (exceeded " << m_TimeoutMs
                      << "ms in stage: " << (m_StageName.empty() ? "<unknown>" : m_StageName) << ")\n";
            std::cerr.flush();
            std::_Exit(124);
        }
    }
}
