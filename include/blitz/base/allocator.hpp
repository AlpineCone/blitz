#pragma once

#include <cstddef>

namespace blitz
{

// The source of all memory Blitz uses. A host program can supply its own.
// Implementations must be thread-safe if they are shared between threads.
class Allocator
{
public:
    virtual ~Allocator() = default;

    // Never returns null. An implementation that runs out of memory must not return.
    [[nodiscard]] virtual void* allocate(std::size_t size, std::size_t alignment) = 0;
    virtual void deallocate(void* memory, std::size_t size, std::size_t alignment) noexcept = 0;
};

// Uses the global heap. This is the default everywhere.
Allocator& systemAllocator();

} // namespace blitz
