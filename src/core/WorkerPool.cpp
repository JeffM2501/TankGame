#include "core/WorkerPool.h"

#include <algorithm>

namespace tg
{

WorkerPool::WorkerPool(std::size_t threads)
{
    m_threads.reserve(threads);
    for (std::size_t i = 0; i < threads; ++i)
    {
        m_threads.emplace_back(
            [this]
            {
                WorkerLoop();
            });
    }
}

WorkerPool::~WorkerPool()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    for (std::thread& t : m_threads)
    {
        t.join();
    }
}

std::size_t WorkerPool::DefaultThreads()
{
    const unsigned cores = std::thread::hardware_concurrency();
    return cores > 1 ? std::min<std::size_t>(cores - 1, 15) : 0;
}

std::size_t WorkerPool::Drain()
{
    std::size_t finished = 0;
    for (std::size_t i = m_next.fetch_add(1); i < m_count; i = m_next.fetch_add(1))
    {
        (*m_job)(i);
        ++finished;
    }
    return finished;
}

void WorkerPool::WorkerLoop()
{
    std::uint64_t seen = 0;
    std::unique_lock lock(m_mutex);
    for (;;)
    {
        m_wake.wait(lock,
                    [&]
                    {
                        return m_stop || m_generation != seen;
                    });
        if (m_stop)
        {
            return;
        }
        seen = m_generation;
        ++m_active;
        lock.unlock();
        const std::size_t finished = Drain();
        lock.lock();
        m_done += finished;
        --m_active;
        if (m_active == 0)
        {
            m_finished.notify_all();
        }
    }
}

void WorkerPool::Run(std::size_t count, const std::function<void(std::size_t)>& job)
{
    if (count == 0)
    {
        return;
    }
    if (m_threads.empty() || count == 1)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            job(i);
        }
        return;
    }
    {
        // A worker that woke late for the last run (after the others had
        // finished it) may still be in Drain(), finding nothing; wait it out
        // so the run's fields can be set without racing anyone.
        std::unique_lock lock(m_mutex);
        m_finished.wait(lock,
                        [&]
                        {
                            return m_active == 0;
                        });
        m_job = &job;
        m_count = count;
        m_done = 0;
        m_next.store(0);
        ++m_generation;
    }
    m_wake.notify_all();
    const std::size_t finished = Drain();
    std::unique_lock lock(m_mutex);
    m_done += finished;
    m_finished.wait(lock,
                    [&]
                    {
                        return m_done == m_count && m_active == 0;
                    });
}

} // namespace tg
