#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace blitz
{

enum class MemoryAccess : std::uint8_t
{
    Write, // Reading and writing, as at the start.
    Read,
    Execute // Reading and running, but not writing.
};

// Pages of memory from the operating system that can hold machine code. They start as zero.
class ExecutableMemory
{
public:
    // Holds nothing if the system has no memory left.
    explicit ExecutableMemory(std::size_t size);
    ExecutableMemory(const ExecutableMemory&) = delete;
    ExecutableMemory& operator=(const ExecutableMemory&) = delete;
    ~ExecutableMemory();

    [[nodiscard]] static std::size_t pageSize();

    [[nodiscard]] std::span<std::uint8_t> bytes() const { return content; }

    // Changes full pages. Returns whether the system allows it.
    [[nodiscard]] bool protect(std::size_t offset, std::size_t size, MemoryAccess access);

private:
    std::span<std::uint8_t> content;
};

} // namespace blitz
