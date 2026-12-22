// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

// One worker, one lifetime. The mutex is never held during work or join.
class CStopWait
{
public:
    void RequestStop()
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Stopping = true;
        }
        m_Wake.notify_one();
    }

    bool Stopping()
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Stopping;
    }

    bool Wait(std::chrono::milliseconds interval)
    {
        std::unique_lock<std::mutex> lock(m_Mutex);
        return m_Wake.wait_for(lock, interval, [this] { return m_Stopping; });
    }

private:
    std::mutex m_Mutex;
    std::condition_variable m_Wake;
    bool m_Stopping = false;
};
