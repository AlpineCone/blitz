#include "blitz/base/threadPool.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <atomic>
#include <vector>

namespace blitz::testing
{
namespace
{

const TestCase EveryIndexOnce("ThreadPool: runs every index once", [](Test& test)
{
    for (const std::size_t workers : {1U, 2U, 7U})
    {
        ThreadPool pool(workers);
        std::vector<std::atomic<int>> visits(10000);
        test.expect(parallelFor(pool, visits.size(), [&](std::size_t index) { ++visits[index]; }));
        test.expect(std::ranges::all_of(visits, [](const auto& count) { return count == 1; }));
    }
});

const TestCase Nested("ThreadPool: nested loops do not deadlock", [](Test& test)
{
    ThreadPool pool(2);
    std::atomic<int> total = 0;
    for (int round = 0; round < 50; ++round)
    {
        parallelFor(pool, 8, [&](std::size_t)
        {
            parallelFor(pool, 8,
                        [&](std::size_t) { parallelFor(pool, 4, [&](std::size_t) { ++total; }); });
        });
    }
    test.expectEqual(total.load(), 50 * 8 * 8 * 4);
});

const TestCase Cancellation("ThreadPool: stops after cancellation", [](Test& test)
{
    ThreadPool pool(2);
    CancellationToken token;
    std::atomic<int> ran = 0;
    const bool finished = parallelFor(pool, 1000, [&](std::size_t)
    {
        ++ran;
        token.cancel();
    }, &token);
    test.expect(!finished);
    test.expect(ran.load() <= 3, "at most one body per thread runs after cancellation");
});

// Runs everything on the calling thread, as a single-threaded host program might.
class InlineExecutor final : public Executor
{
public:
    [[nodiscard]] std::size_t workerCount() const override { return 3; }

    void submit(Job job) override { job(); }
};

const TestCase CustomExecutor("ThreadPool: accepts another executor", [](Test& test)
{
    InlineExecutor executor;
    int total = 0;
    parallelFor(executor, 10, [&](std::size_t index) { total += static_cast<int>(index); });
    test.expectEqual(total, 45);
});

} // namespace
} // namespace blitz::testing
