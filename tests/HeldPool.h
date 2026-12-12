// For tests of work on the thread pool (diagrams drawn on workers).
#pragma once

#include <QSemaphore>
#include <QThreadPool>

#include <utility>

// Holds the thread pool's one worker (the pool cut to one) until released:
// diagrams to draw wait behind it, for as long as a test needs.
class HeldPool
{
public:
    HeldPool()
        : m_threads(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(1);
        QThreadPool::globalInstance()->start([this] { m_gate.acquire(); });
    }
    ~HeldPool()
    {
        release();
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(m_threads);
    }
    HeldPool(const HeldPool &) = delete;
    HeldPool &operator=(const HeldPool &) = delete;
    void release()
    {
        if (!std::exchange(m_released, true))
            m_gate.release();
    }

private:
    int m_threads;
    QSemaphore m_gate;
    bool m_released = false;
};
