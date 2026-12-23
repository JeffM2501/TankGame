#pragma once

// A fixed set of worker threads for fork-join work: run(count, job) calls
// job(0) .. job(count-1) spread over the workers and the calling thread, and
// returns once every call has finished. Jobs must not call run() themselves.
// With no workers (threads = 0) everything runs on the caller, in order.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace tg {

class WorkerPool {
public:
    explicit WorkerPool(std::size_t threads);
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    void run(std::size_t count, const std::function<void(std::size_t)>& job);
    [[nodiscard]] std::size_t threadCount() const { return m_threads.size(); }

    // Workers worth having on this machine: one per core, less the caller's.
    [[nodiscard]] static std::size_t defaultThreads();

private:
    void workerLoop();
    std::size_t drain(); // takes indices until none are left; returns how many it ran

    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_finished;
    // Set under m_mutex while no worker is in drain(); read by drain().
    const std::function<void(std::size_t)>* m_job = nullptr;
    std::size_t m_count = 0;
    std::atomic<std::size_t> m_next{0};
    std::size_t m_done = 0;         // calls finished (guarded by m_mutex)
    std::size_t m_active = 0;       // workers in drain() (guarded by m_mutex)
    std::uint64_t m_generation = 0; // bumped for each run()
    bool m_stop = false;
};

} // namespace tg
