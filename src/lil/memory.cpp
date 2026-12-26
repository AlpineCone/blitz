#include "blitz/lil/memory.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace blitz::lil
{

namespace
{

// Every allocation costs something, so endless small ones reach the limit too. A freed one
// still takes its place in the list, because its number is never used again.
constexpr std::uint64_t Overhead = 128;
constexpr std::uint64_t FreedOverhead = 8;

} // namespace

Result<Scalar> Memory::allocate(std::uint64_t size, std::uint64_t alignment, std::string label,
                                Region region)
{
    const std::uint32_t pointerBits = layout.pointerBits();
    const std::uint64_t lastAddress = WideInt::allOnes(pointerBits).toUnsigned().value_or(0) / 2;
    // The gap keeps the end of one allocation apart from the start of the next.
    const std::uint64_t address = alignTo(nextAddress + 1, std::max<std::uint64_t>(alignment, 16));
    if (size > limit || used + Overhead > limit - size || address > lastAddress ||
        size > lastAddress - address)
    {
        return failure("the program needs more memory than the limit allows");
    }
    used += size + Overhead;
    nextAddress = address + size;
    auto allocation = std::make_unique<Allocation>();
    allocation->address = address;
    allocation->size = size;
    allocation->label = std::move(label);
    allocation->region = region;
    allocation->bytes.resize(size);
    allocation->poison.resize(size, true);
    const Origin origin = FirstAllocation + static_cast<Origin>(allocations.size());
    allocations.push_back(std::move(allocation));
    origins.emplace(address, origin);
    return Scalar{.bits = WideInt(pointerBits, address), .origin = origin};
}

Result<void> Memory::free(const Scalar& pointer)
{
    const Allocation* allocation = owner(pointer);
    if (pointer.isPoison || allocation == nullptr ||
        pointer.bits.toUnsigned() != allocation->address)
    {
        return failure("frees memory that is not a live allocation");
    }
    if (allocation->region != Region::Heap)
    {
        return failure(std::format("frees {}, which is not heap memory", allocation->label));
    }
    release(pointer);
    return {};
}

void Memory::release(const Scalar& pointer)
{
    const Allocation* allocation = owner(pointer);
    check(allocation != nullptr, "the memory was released already");
    used -= allocation->size + Overhead - FreedOverhead;
    const auto position = origins.find(allocation->address);
    allocations[position->second - FirstAllocation] = nullptr;
    origins.erase(position);
}

const Memory::Allocation* Memory::owner(const Scalar& pointer) const
{
    if (pointer.origin >= FirstAllocation)
    {
        return allocations[pointer.origin - FirstAllocation].get();
    }
    if (pointer.origin == NoOrigin)
    {
        return nullptr;
    }
    const auto next = origins.upper_bound(pointer.bits.toUnsigned().value_or(0));
    if (next == origins.begin())
    {
        return nullptr;
    }
    const Allocation* allocation = allocations[std::prev(next)->second - FirstAllocation].get();
    return allocation->isExposed ? allocation : nullptr;
}

Memory::Allocation* Memory::owner(const Scalar& pointer)
{
    return const_cast<Allocation*>(std::as_const(*this).owner(pointer));
}

Result<Memory::Range> Memory::find(const Scalar& pointer, std::uint64_t size,
                                   std::uint64_t alignment, bool isWrite)
{
    if (pointer.isPoison)
    {
        return failure("the address is poison");
    }
    const std::uint64_t address = pointer.bits.toUnsigned().value_or(0);
    Allocation* allocation = owner(pointer);
    if (allocation == nullptr)
    {
        return failure(pointer.origin >= FirstAllocation ? "the memory no longer exists"
                       : address == 0                    ? "accesses the null pointer"
                                                         : "the pointer belongs to no allocation");
    }
    if (!allocation->isLive)
    {
        return failure(std::format("{} no longer exists", allocation->label));
    }
    const std::uint64_t offset = address - allocation->address;
    if (offset > allocation->size || size > allocation->size - offset)
    {
        return failure(std::format("accesses {} bytes at offset {} of {}, which has {} bytes", size,
                                   static_cast<std::int64_t>(offset), allocation->label,
                                   allocation->size));
    }
    if (address % alignment != 0)
    {
        return failure(std::format("the address is not aligned to {} bytes", alignment));
    }
    if (isWrite && allocation->isConst)
    {
        return failure(std::format("writes to {}, which is constant", allocation->label));
    }
    return Range{.allocation = allocation, .offset = static_cast<std::size_t>(offset)};
}

// Copies the bits of one value out of memory. `storageBits` counts the bits that belong to it,
// including the unused high bits of a narrow integer.
void Memory::loadScalar(Allocation& allocation, std::uint64_t bitOffset, std::uint32_t storageBits,
                        Scalar& target, bool isPointer, bool freezes)
{
    const std::uint32_t width = target.bits.width();
    const std::uint64_t firstByte = bitOffset / 8;
    const std::uint64_t lastByte = (bitOffset + storageBits - 1) / 8;
    for (std::uint64_t byte = firstByte; byte <= lastByte; ++byte)
    {
        target.isPoison |= !freezes && allocation.poison[byte];
    }
    if (target.isPoison)
    {
        return;
    }
    if (bitOffset % 8 == 0)
    {
        SmallVector<words::Word, 2> content;
        content.resize((width + words::WordBits - 1) / words::WordBits);
        for (std::uint64_t byte = 0; byte < (std::uint64_t{storageBits} + 7) / 8; ++byte)
        {
            const std::uint8_t value = allocation.poison[firstByte + byte]
                                           ? std::uint8_t{0}
                                           : allocation.bytes[firstByte + byte];
            if (byte * 8 < width)
            {
                content[byte / 8] |= words::Word{value} << (byte % 8 * 8);
            }
            // The unused bits of a narrow integer must be zero.
            const std::uint64_t kept = byte * 8 >= width ? 0 : width - byte * 8;
            target.isPoison |= storageBits > width && kept < 8 && (value >> kept) != 0;
        }
        target.bits = WideInt(width, content);
    }
    else
    {
        for (std::uint32_t bit = 0; bit < width; ++bit)
        {
            const std::uint64_t position = bitOffset + bit;
            if (!allocation.poison[position / 8] &&
                (allocation.bytes[position / 8] >> (position % 8) & 1) != 0)
            {
                target.bits |= WideInt::one(width).shiftLeft(bit);
            }
        }
    }
    if (isPointer)
    {
        target.origin = ExposedOrigin;
    }
    if (allocation.pointers.empty())
    {
        return;
    }
    if (isPointer)
    {
        const Origin origin = allocation.pointers[firstByte].origin;
        bool isWhole = origin != NoOrigin;
        for (std::uint64_t byte = firstByte; byte <= lastByte; ++byte)
        {
            const PointerByte& piece = allocation.pointers[byte];
            isWhole &= piece.origin == origin && piece.index == byte - firstByte;
        }
        target.origin = isWhole ? origin : ExposedOrigin;
        return;
    }
    for (std::uint64_t byte = firstByte; byte <= lastByte; ++byte)
    {
        if (const Origin origin = allocation.pointers[byte].origin; origin >= FirstAllocation)
        {
            expose({.bits = {}, .origin = origin});
        }
    }
}

void Memory::storeScalar(Allocation& allocation, std::uint64_t bitOffset, std::uint32_t storageBits,
                         const Scalar& value, bool isPointer)
{
    const std::uint32_t width = value.bits.width();
    const std::uint64_t firstByte = bitOffset / 8;
    const std::uint64_t lastByte = (bitOffset + storageBits - 1) / 8;
    if (isPointer && allocation.pointers.empty())
    {
        allocation.pointers.resize(allocation.bytes.size());
    }
    for (std::uint64_t byte = firstByte; byte <= lastByte; ++byte)
    {
        if (bitOffset % 8 == 0 && storageBits % 8 == 0)
        {
            const std::uint64_t position = (byte - firstByte) * 8;
            allocation.bytes[byte] =
                position < width ? static_cast<std::uint8_t>(value.bits.asWords()[position / 64] >>
                                                             (position % 64))
                                 : std::uint8_t{0};
            allocation.poison[byte] = value.isPoison;
        }
        else if (value.isPoison)
        {
            allocation.poison[byte] = true;
        }
        if (!allocation.pointers.empty())
        {
            allocation.pointers[byte] = {.origin = isPointer ? value.origin : NoOrigin,
                                         .index = static_cast<std::uint8_t>(byte - firstByte)};
        }
    }
    if (bitOffset % 8 != 0 || storageBits % 8 != 0)
    {
        // Lanes that share bytes. The caller cleared the bytes first.
        for (std::uint32_t bit = 0; bit < width; ++bit)
        {
            const std::uint64_t position = bitOffset + bit;
            const auto mask = static_cast<std::uint8_t>(1U << (position % 8));
            allocation.bytes[position / 8] |= value.bits.bit(bit) ? mask : std::uint8_t{0};
        }
    }
}

Result<RuntimeValue> Memory::load(Type type, const Scalar& pointer, std::uint64_t alignment,
                                  std::uint32_t vectorScale, bool freezes)
{
    const std::uint32_t width = type.elementBits(layout.pointerBits());
    const std::size_t lanes = std::size_t{type.laneCount()} * (type.isScalable() ? vectorScale : 1);
    const std::uint64_t size =
        type.isVector() ? (std::uint64_t{width} * lanes + 7) / 8 : accessSize(type, layout);
    const Result<Range> range = find(pointer, size, alignment, false);
    if (!range)
    {
        return std::unexpected(range.error());
    }
    const std::uint32_t storageBits =
        type.isVector() ? width : static_cast<std::uint32_t>(size * 8);
    RuntimeValue value(type, SmallVector<Scalar, 1>());
    for (std::size_t lane = 0; lane < lanes; ++lane)
    {
        Scalar& target = value.lanes.emplace(WideInt::zero(width), NoOrigin, false);
        loadScalar(*range->allocation, range->offset * 8 + lane * std::uint64_t{width}, storageBits,
                   target, type.holdsPointers(), freezes);
    }
    return value;
}

Result<void> Memory::store(const RuntimeValue& value, const Scalar& pointer,
                           std::uint64_t alignment)
{
    const Type type = value.type;
    const std::uint32_t width = type.elementBits(layout.pointerBits());
    const std::uint64_t size = type.isVector() ? (std::uint64_t{width} * value.lanes.size() + 7) / 8
                                               : accessSize(type, layout);
    const Result<Range> range = find(pointer, size, alignment, true);
    if (!range)
    {
        return std::unexpected(range.error());
    }
    Allocation& allocation = *range->allocation;
    const std::uint32_t storageBits =
        type.isVector() ? width : static_cast<std::uint32_t>(size * 8);
    for (std::uint64_t byte = 0; byte < size; ++byte)
    {
        allocation.bytes[range->offset + byte] = 0;
        allocation.poison[range->offset + byte] = false;
    }
    for (std::size_t lane = 0; lane < value.lanes.size(); ++lane)
    {
        storeScalar(allocation, range->offset * 8 + lane * std::uint64_t{width}, storageBits,
                    value.lanes[lane], type.holdsPointers());
    }
    return {};
}

Result<void> Memory::move(const Scalar& to, const Scalar& from, std::uint64_t size,
                          std::uint64_t alignment, bool mayOverlap)
{
    if (size == 0)
    {
        return to.isPoison || from.isPoison ? failure("the address is poison") : Result<void>();
    }
    const Result<Range> source = find(from, size, alignment, false);
    const Result<Range> target = find(to, size, alignment, true);
    if (!source || !target)
    {
        return std::unexpected(source ? target.error() : source.error());
    }
    Allocation& input = *source->allocation;
    Allocation& output = *target->allocation;
    const std::size_t distance = source->offset > target->offset ? source->offset - target->offset
                                                                 : target->offset - source->offset;
    const bool overlaps = &input == &output && distance != 0 && distance < size;
    if (output.pointers.empty() && !input.pointers.empty())
    {
        output.pointers.resize(output.bytes.size());
    }
    const auto copyByte = [&](std::size_t index)
    {
        const std::size_t sourceIndex = source->offset + index;
        const std::size_t targetIndex = target->offset + index;
        output.bytes[targetIndex] = input.bytes[sourceIndex];
        output.poison[targetIndex] = input.poison[sourceIndex] || (overlaps && !mayOverlap);
        if (!output.pointers.empty())
        {
            output.pointers[targetIndex] =
                input.pointers.empty() ? PointerByte{} : input.pointers[sourceIndex];
        }
    };
    const bool isForward = target->offset <= source->offset;
    for (std::size_t index = 0; index < size; ++index)
    {
        copyByte(isForward ? index : size - 1 - index);
    }
    return {};
}

Result<void> Memory::fill(const Scalar& to, const Scalar& byte, std::uint64_t size,
                          std::uint64_t alignment)
{
    if (size == 0)
    {
        return to.isPoison ? failure("the address is poison") : Result<void>();
    }
    const Result<Range> range = find(to, size, alignment, true);
    if (!range)
    {
        return std::unexpected(range.error());
    }
    Allocation& allocation = *range->allocation;
    const auto value = static_cast<std::uint8_t>(byte.bits.toUnsigned().value_or(0));
    for (std::size_t index = range->offset; index < range->offset + size; ++index)
    {
        allocation.bytes[index] = value;
        allocation.poison[index] = byte.isPoison;
        if (!allocation.pointers.empty())
        {
            allocation.pointers[index] = {};
        }
    }
    return {};
}

Result<std::vector<std::uint8_t>> Memory::readBytes(const Scalar& pointer, std::uint64_t size)
{
    const Result<Range> range = find(pointer, size, 1, false);
    if (!range)
    {
        return std::unexpected(range.error());
    }
    const Allocation& allocation = *range->allocation;
    const auto start = static_cast<std::ptrdiff_t>(range->offset);
    const auto end = start + static_cast<std::ptrdiff_t>(size);
    if (std::ranges::contains(allocation.poison.begin() + start, allocation.poison.begin() + end,
                              true))
    {
        return failure("reads memory that was never written");
    }
    return std::vector<std::uint8_t>(allocation.bytes.begin() + start,
                                     allocation.bytes.begin() + end);
}

Result<void> Memory::writeBytes(const Scalar& pointer, std::span<const std::uint8_t> bytes)
{
    const Result<Range> range = find(pointer, bytes.size(), 1, true);
    if (!range)
    {
        return std::unexpected(range.error());
    }
    Allocation& allocation = *range->allocation;
    for (std::size_t index = 0; index < bytes.size(); ++index)
    {
        allocation.bytes[range->offset + index] = bytes[index];
        allocation.poison[range->offset + index] = false;
        if (!allocation.pointers.empty())
        {
            allocation.pointers[range->offset + index] = {};
        }
    }
    return {};
}

Memory::Snapshot Memory::snapshot(const Scalar& pointer) const
{
    Snapshot result;
    const Allocation* allocation = owner(pointer);
    if (allocation == nullptr)
    {
        return result;
    }
    result.bytes = allocation->bytes;
    const std::size_t pointerSize = layout.pointerBits() / 8;
    for (std::size_t offset = 0; offset < result.bytes.size(); ++offset)
    {
        if (allocation->poison[offset])
        {
            result.bytes[offset] = 0;
        }
    }
    const auto& marks = allocation->pointers;
    for (std::size_t offset = 0; offset + pointerSize <= marks.size(); ++offset)
    {
        bool isWhole = marks[offset].origin >= FirstAllocation;
        std::uint64_t address = 0;
        for (std::size_t index = 0; index < pointerSize && isWhole; ++index)
        {
            const PointerByte& mark = marks[offset + index];
            isWhole = mark.origin == marks[offset].origin && mark.index == index;
            address |= std::uint64_t{result.bytes[offset + index]} << (index * 8);
        }
        if (isWhole)
        {
            result.pointers.push_back(
                {.offset = offset, .address = address, .origin = marks[offset].origin});
            offset += pointerSize - 1;
        }
    }
    return result;
}

void Memory::expose(const Scalar& pointer)
{
    if (Allocation* allocation = owner(pointer))
    {
        allocation->isExposed = true;
    }
}

void Memory::setConst(const Scalar& pointer)
{
    owner(pointer)->isConst = true;
}

void Memory::setLive(const Scalar& pointer, bool isLive)
{
    Allocation* allocation = owner(pointer);
    allocation->isLive = isLive;
    allocation->poison.assign(allocation->size, true);
    allocation->pointers = {};
}

bool Memory::isInbounds(const Scalar& pointer) const
{
    const Allocation* allocation = owner(pointer);
    return allocation != nullptr &&
           pointer.bits.toUnsigned().value_or(0) - allocation->address <= allocation->size;
}

} // namespace blitz::lil
