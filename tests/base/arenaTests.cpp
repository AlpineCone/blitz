#include "blitz/base/arena.hpp"
#include "support/test.hpp"

#include <cstdint>
#include <cstring>

namespace blitz::testing
{
namespace
{

// Counts what is still allocated, to prove that nothing leaks.
class CountingAllocator final : public Allocator
{
public:
    void* allocate(std::size_t size, std::size_t alignment) override
    {
        liveBytes += size;
        ++calls;
        return systemAllocator().allocate(size, alignment);
    }

    void deallocate(void* memory, std::size_t size, std::size_t alignment) noexcept override
    {
        liveBytes -= size;
        systemAllocator().deallocate(memory, size, alignment);
    }

    std::size_t liveBytes = 0;
    std::size_t calls = 0;
};

const TestCase Alignment("Arena: respects size and alignment", [](Test& test)
{
    CountingAllocator memory;
    {
        Arena arena(memory);
        Random random(1);
        std::byte* previousEnd = nullptr;
        for (int round = 0; round < 5000; ++round)
        {
            const std::size_t alignment = std::size_t{1} << random.below(8);
            const std::size_t size = random.below(round % 100 == 0 ? 100000 : 64);
            auto* block = static_cast<std::byte*>(arena.allocate(size, alignment));
            test.expect(reinterpret_cast<std::uintptr_t>(block) % alignment == 0, "misaligned");
            std::memset(block, 0xab, size); // Sanitizers catch blocks that are too small.
            previousEnd = block + size;
        }
        test.expect(previousEnd != nullptr);
        test.expectEqual(arena.reservedBytes(), memory.liveBytes);
    }
    test.expectEqual(memory.liveBytes, 0U, "memory leaked");
});

const TestCase Reset("Arena: reuses its block after a reset", [](Test& test)
{
    CountingAllocator memory;
    Arena arena(memory);
    for (int count = 0; count < 100; ++count)
    {
        (void)arena.createArray<int>(100);
    }
    arena.reset();
    const std::size_t callsBefore = memory.calls;
    (void)arena.createArray<int>(100);
    test.expectEqual(memory.calls, callsBefore, "a reset arena should not allocate");
});

const TestCase Contents("Arena: creates objects, arrays and strings", [](Test& test)
{
    struct Pair
    {
        int first;
        int second;
    };
    Arena arena;
    const Pair* pair = arena.create<Pair>(1, 2);
    const std::string_view text = arena.copyString("blitz");
    const std::span<int> zeros = arena.createArray<int>(3);
    Arena moved = std::move(arena);
    test.expectEqual(pair->first + pair->second, 3);
    test.expectEqual(text, "blitz");
    test.expectEqual(zeros[0] + zeros[1] + zeros[2], 0);
    test.expect(moved.createArray<int>(0).empty());
});

} // namespace
} // namespace blitz::testing
