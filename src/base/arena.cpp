#include "blitz/base/arena.hpp"

namespace blitz
{

Arena::Arena(Arena&& other) noexcept
    : source(other.source), newest(std::exchange(other.newest, nullptr)),
      cursor(std::exchange(other.cursor, nullptr)), limit(std::exchange(other.limit, nullptr)),
      reserved(std::exchange(other.reserved, 0)),
      nextBlockSize(std::exchange(other.nextBlockSize, firstBlockSize))
{}

Arena& Arena::operator=(Arena&& other) noexcept
{
    if (this != &other)
    {
        release();
        source = other.source;
        newest = std::exchange(other.newest, nullptr);
        cursor = std::exchange(other.cursor, nullptr);
        limit = std::exchange(other.limit, nullptr);
        reserved = std::exchange(other.reserved, 0);
        nextBlockSize = std::exchange(other.nextBlockSize, firstBlockSize);
    }
    return *this;
}

std::string_view Arena::copyString(std::string_view text)
{
    if (text.empty())
    {
        return {};
    }
    char* copy = static_cast<char*>(allocate(text.size(), 1));
    std::memcpy(copy, text.data(), text.size());
    return {copy, text.size()};
}

void* Arena::allocateSlow(std::size_t size, std::size_t alignment)
{
    const std::size_t overhead = sizeof(Block) + alignment;
    if (size > std::numeric_limits<std::size_t>::max() - overhead) [[unlikely]]
    {
        fatalError("arena allocation is too large");
    }
    const std::size_t needed = size + overhead;
    const bool needsOwnBlock = needed > nextBlockSize;
    const std::size_t blockSize = needsOwnBlock ? needed : nextBlockSize;

    void* memory = source->allocate(blockSize, alignof(std::max_align_t));
    Block* block = std::construct_at(static_cast<Block*>(memory),
                                     Block{.previous = nullptr, .size = blockSize});
    reserved += blockSize;

    if (needsOwnBlock && newest != nullptr)
    {
        // Put a large block behind the current one, whose free space is still useful.
        block->previous = newest->previous;
        newest->previous = block;
        const auto address = reinterpret_cast<std::uintptr_t>(block + 1);
        const std::size_t padding = (0 - address) & (alignment - 1);
        return reinterpret_cast<std::byte*>(block + 1) + padding;
    }

    block->previous = newest;
    useBlock(block);
    nextBlockSize = std::min(nextBlockSize * 2, largestBlockSize);
    return allocate(size, alignment);
}

void Arena::useBlock(Block* block)
{
    newest = block;
    cursor = reinterpret_cast<std::byte*>(block + 1);
    limit = reinterpret_cast<std::byte*>(block) + block->size;
}

void Arena::reset()
{
    if (newest == nullptr)
    {
        return;
    }
    Block* kept = newest;
    newest = kept->previous;
    release();
    kept->previous = nullptr;
    reserved = kept->size;
    useBlock(kept);
}

void Arena::release()
{
    while (newest != nullptr)
    {
        Block* previous = newest->previous;
        source->deallocate(newest, newest->size, alignof(std::max_align_t));
        newest = previous;
    }
    cursor = nullptr;
    limit = nullptr;
    reserved = 0;
}

} // namespace blitz
