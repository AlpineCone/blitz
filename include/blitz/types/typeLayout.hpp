#pragma once

#include "blitz/base/hashMap.hpp"
#include "blitz/target/dataLayout.hpp"
#include "blitz/types/typeTable.hpp"

#include <cstdint>
#include <span>

namespace blitz
{

// Errors are numbers of this width. Zero means success.
inline constexpr std::uint32_t ErrorCodeBits = 32;

// Works out how types are stored in memory on one target. Results are remembered, so a layout
// object must not be shared between threads.
class TypeLayouts
{
public:
    TypeLayouts(const TypeTable& typeTable, const DataLayout& target,
                Allocator& memory = systemAllocator())
        : types(&typeTable), data(target), known(memory), storage(memory)
    {}

    // Fails for types without a fixed size: undefined and endlessly nested types, scalable
    // vectors, and types too large for the target.
    Result<MemoryLayout> layout(Type type);

    // The size without padding, which is what a field of a packed struct takes.
    Result<std::uint64_t> packedBits(Type type);

    // Where each part of a composite type starts, in bits from its beginning:
    // - the fields of a struct or union, and the members of a tuple, in the order written
    // - the pointer and length of a slice
    // - the error code and value of an error result
    // - the case number and payload of a variant
    Result<std::span<const std::uint64_t>> partOffsets(Type type);

    // The integer that says which case of a variant is active.
    [[nodiscard]] std::uint32_t variantTagBits(Type type) const;

private:
    struct Entry
    {
        bool isComplete = false;
        MemoryLayout layout = {};
        std::span<const std::uint64_t> offsets = {};
    };

    // One part of a composite type, before it has a place.
    struct Part
    {
        MemoryLayout layout;
        std::uint64_t bits;
    };

    Result<Entry> find(Type type);
    Result<Entry> compute(Type type);
    Result<Entry> computeRecord(Type type);
    Result<Entry> computeVariant(Type type);
    Result<Entry> place(Type type, std::span<const Part> parts, const RecordOptions& options);
    Result<Part> partOf(Type type);
    [[nodiscard]] std::unexpected<Error> tooLarge(Type type) const;

    const TypeTable* types;
    DataLayout data;
    HashMap<Type, Entry> known;
    Arena storage;
};

} // namespace blitz
