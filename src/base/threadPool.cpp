#include "blitz/base/threadPool.hpp"

#include <algorithm>
#include <utility>

namespace blitz
{
namespace
{

struct ParallelState
{
    std::atomic<std::size_t> next = 0;
    std::atomic<bool> skipped = false;
    std::mutex mutex;
    std::condition_variable finished;
    std::size_t completed = 0;
};

// Claims and runs indexes until none are left. `body` is only touched for a claimed index,
// so a helper that starts after the caller has returned never uses it.
void runIndexes(ParallelState& state, std::size_t count, FunctionRef<void(std::size_t)> body,
                const CancellationToken* cancellation)
{
    std::size_t done = 0;
    for (;;)
    {
        const std::size_t index = state.next.fetch_add(1, std::memory_order_relaxed);
        if (index >= count)
        {
            break;
        }
        if (cancellation != nullptr && cancellation->isCancelled())
        {
            state.skipped.store(true, std::memory_order_relaxed);
        }
        else
        {
            body(index);
        }
        ++done;
    }
    if (done != 0)
    {
        const std::scoped_lock lock(state.mutex);
        state.completed += done;
        if (state.completed == count)
        {
            state.finished.notify_all();
        }
    }
}

} // namespace

bool parallelFor(Executor& executor, std::size_t count, FunctionRef<void(std::size_t)> body,
                 const CancellationToken* cancellation)
{
    if (count == 0)
    {
        return true;
    }
    // Helpers may start late, so they share ownership of the state.
    const auto state = std::make_shared<ParallelState>();
    const std::size_t helpers = std::min(executor.workerCount(), count - 1);
    for (std::size_t helper = 0; helper < helpers; ++helper)
    {
        executor.submit([state, count, body, cancellation]
        { runIndexes(*state, count, body, cancellation); });
    }
    runIndexes(*state, count, body, cancellation);

    std::unique_lock lock(state->mutex);
    state->finished.wait(lock, [&] { return state->completed == count; });
    return !state->skipped.load(std::memory_order_relaxed);
}

ThreadPool::ThreadPool(std::size_t workers)
{
    if (workers == 0)
    {
        workers = std::max(1U, std::thread::hardware_concurrency()) - 1;
    }
    threads.reserve(workers);
    for (std::size_t index = 0; index < workers; ++index)
    {
        threads.emplace_back([this] { work(); });
    }
}

ThreadPool::~ThreadPool()
{
    {
        const std::scoped_lock lock(mutex);
        stopping = true;
    }
    jobReady.notify_all();
    for (std::thread& thread : threads)
    {
        thread.join();
    }
}

void ThreadPool::submit(Job job)
{
    if (threads.empty())
    {
        job();
        return;
    }
    {
        const std::scoped_lock lock(mutex);
        jobs.push_back(std::move(job));
    }
    jobReady.notify_one();
}

void ThreadPool::work()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock lock(mutex);
            jobReady.wait(lock, [this] { return stopping || !jobs.empty(); });
            if (jobs.empty())
            {
                return;
            }
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        job();
    }
}

} // namespace blitz
