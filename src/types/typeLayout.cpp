#include "blitz/types/typeLayout.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <numeric>

namespace blitz
{

Result<MemoryLayout> TypeLayouts::layout(Type type)
{
    return find(type).transform([](const Entry& entry) { return entry.layout; });
}

Result<std::span<const std::uint64_t>> TypeLayouts::partOffsets(Type type)
{
    return find(type).transform([](const Entry& entry) { return entry.offsets; });
}

Result<std::uint64_t> TypeLayouts::packedBits(Type type)
{
    switch (types->kind(type))
    {
    case TypeKind::Bool:
        return 1;
    case TypeKind::Int:
        return types->intBits(type);
    case TypeKind::Float:
        return floatFormat(types->floatKind(type)).bits;
    case TypeKind::Enum:
        if (types->isDefined(type))
        {
            return packedBits(types->element(type));
        }
        break;
    default:
        break;
    }
    return layout(type).transform([](const MemoryLayout& memory) { return memory.size * 8; });
}

std::uint32_t TypeLayouts::variantTagBits(Type type) const
{
    const std::size_t cases = types->variantCases(type).size();
    return std::max(8U, std::bit_ceil(static_cast<std::uint32_t>(std::bit_width(cases - 1))));
}

std::unexpected<Error> TypeLayouts::tooLarge(Type type) const
{
    return failure(std::format("type '{}' is too large for the target", types->toString(type)));
}

Result<TypeLayouts::Entry> TypeLayouts::find(Type type)
{
    if (const Entry* entry = known.find(type))
    {
        if (!entry->isComplete)
        {
            return failure(std::format("type '{}' contains itself", types->toString(type)));
        }
        return *entry;
    }
    known.insert(type, Entry{});
    Result<Entry> entry = compute(type);
    if (!entry)
    {
        known.erase(type); // The type may be defined later.
        return entry;
    }
    entry->isComplete = true;
    *known.find(type) = *entry;
    return entry;
}

Result<TypeLayouts::Part> TypeLayouts::partOf(Type type)
{
    const Result<MemoryLayout> memory = layout(type);
    if (!memory)
    {
        return std::unexpected(memory.error());
    }
    const Result<std::uint64_t> bits = packedBits(type);
    if (!bits)
    {
        return std::unexpected(bits.error());
    }
    return Part{.layout = *memory, .bits = *bits};
}

Result<TypeLayouts::Entry> TypeLayouts::compute(Type type)
{
    const auto simple = [](const MemoryLayout& memory) { return Entry{.layout = memory}; };
    switch (types->kind(type))
    {
    case TypeKind::Void:
    case TypeKind::Never:
        return simple({0, 1});
    case TypeKind::Bool:
        return simple({1, 1});
    case TypeKind::Int:
        return simple(data.integer(types->intBits(type)));
    case TypeKind::PointerInt:
    case TypeKind::Pointer:
    case TypeKind::Function: // A function value is the address of its code.
        return simple(data.pointer());
    case TypeKind::Float:
        return simple(data.floatingPoint(types->floatKind(type)));
    case TypeKind::RawBytes:
        if (types->count(type) > data.largestObjectSize())
        {
            return tooLarge(type);
        }
        return simple({types->count(type), 1});
    case TypeKind::ErrorSet:
        return simple(data.integer(ErrorCodeBits));
    case TypeKind::Slice:
    {
        const Part word{.layout = data.pointer(), .bits = data.pointerBits()};
        return place(type, std::array{word, word}, {});
    }
    case TypeKind::Array:
    {
        const Result<MemoryLayout> element = layout(types->element(type));
        if (!element)
        {
            return std::unexpected(element.error());
        }
        const std::uint64_t count = types->count(type);
        if (element->size != 0 && count > data.largestObjectSize() / element->size)
        {
            return tooLarge(type);
        }
        return simple({element->size * count, element->alignment});
    }
    case TypeKind::Vector:
    {
        if (types->isScalable(type))
        {
            return failure(
                std::format("the size of '{}' is only known at run time", types->toString(type)));
        }
        const Type elementType = types->element(type);
        Result<std::uint64_t> bits = packedBits(elementType);
        // Bool vectors hold one bit per element. Other elements take whole bytes.
        if (bits && types->kind(elementType) != TypeKind::Bool)
        {
            bits = layout(elementType)->size * 8;
        }
        if (!bits)
        {
            return std::unexpected(bits.error());
        }
        const std::uint64_t count = types->count(type);
        if (count > data.largestObjectSize() / *bits)
        {
            return tooLarge(type);
        }
        return simple(data.vector(count * *bits));
    }
    case TypeKind::Tuple:
    {
        SmallVector<Part, 8> parts;
        for (const Type member : types->members(type))
        {
            const Result<Part> part = partOf(member);
            if (!part)
            {
                return std::unexpected(part.error());
            }
            parts.push(*part);
        }
        return place(type, parts, {});
    }
    case TypeKind::ErrorResult:
    {
        const Result<Part> value = partOf(types->element(type));
        if (!value)
        {
            return std::unexpected(value.error());
        }
        const Part code{.layout = data.integer(ErrorCodeBits), .bits = ErrorCodeBits};
        return place(type, std::array{code, *value}, {.order = FieldOrder::Smallest});
    }
    case TypeKind::Struct:
    case TypeKind::Union:
    case TypeKind::Enum:
    case TypeKind::Variant:
        if (!types->isDefined(type))
        {
            return failure(
                std::format("type '{}' is declared but not defined", types->toString(type)));
        }
        if (types->kind(type) == TypeKind::Enum)
        {
            return find(types->element(type));
        }
        return types->kind(type) == TypeKind::Variant ? computeVariant(type) : computeRecord(type);
    }
    return failure("unknown type");
}

Result<TypeLayouts::Entry> TypeLayouts::computeRecord(Type type)
{
    const RecordOptions& options = types->recordOptions(type);
    SmallVector<Part, 8> parts;
    for (const Field& field : types->fields(type))
    {
        Result<Part> part = partOf(field.type);
        if (!part)
        {
            return std::unexpected(part.error());
        }
        part->layout.alignment = std::max<std::uint64_t>(part->layout.alignment, field.alignment);
        parts.push(*part);
    }
    if (types->kind(type) == TypeKind::Struct)
    {
        return place(type, parts, options);
    }

    MemoryLayout whole{.size = 0, .alignment = std::max(1U, options.alignment)};
    for (const Part& part : parts)
    {
        const bool isPacked = options.order == FieldOrder::Packed;
        whole.size = std::max(whole.size, isPacked ? (part.bits + 7) / 8 : part.layout.size);
        whole.alignment = std::max(whole.alignment, isPacked ? 1 : part.layout.alignment);
    }
    whole.size = alignTo(whole.size, whole.alignment);
    if (whole.size > data.largestObjectSize())
    {
        return tooLarge(type);
    }
    return Entry{.layout = whole, .offsets = storage.createArray<std::uint64_t>(parts.size())};
}

Result<TypeLayouts::Entry> TypeLayouts::computeVariant(Type type)
{
    Part payload{.layout = {.size = 0, .alignment = 1}, .bits = 0};
    for (const VariantCase& choice : types->variantCases(type))
    {
        const Result<MemoryLayout> memory = layout(choice.payload);
        if (!memory)
        {
            return std::unexpected(memory.error());
        }
        payload.layout.size = std::max(payload.layout.size, memory->size);
        payload.layout.alignment = std::max(payload.layout.alignment, memory->alignment);
    }
    payload.layout.size = alignTo(payload.layout.size, payload.layout.alignment);
    payload.bits = payload.layout.size * 8;
    const std::uint32_t tagBits = variantTagBits(type);
    const Part tag{.layout = data.integer(tagBits), .bits = tagBits};
    return place(type, std::array{tag, payload}, {.order = FieldOrder::Smallest});
}

Result<TypeLayouts::Entry> TypeLayouts::place(Type type, std::span<const Part> parts,
                                              const RecordOptions& options)
{
    SmallVector<std::size_t, 8> order;
    order.resize(parts.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    if (options.order == FieldOrder::Smallest)
    {
        // Sizes are multiples of alignments, so falling alignment leaves no gaps, except after a
        // field that asks for extra alignment.
        std::ranges::stable_sort(order, std::ranges::greater{},
                                 [&](std::size_t part) { return parts[part].layout.alignment; });
    }

    const std::uint64_t largest = data.largestObjectSize();
    const std::span<std::uint64_t> offsets = storage.createArray<std::uint64_t>(parts.size());
    MemoryLayout whole{.size = 0, .alignment = std::max(1U, options.alignment)};
    if (options.order == FieldOrder::Packed)
    {
        std::uint64_t position = 0;
        for (std::size_t part = 0; part < parts.size(); ++part)
        {
            offsets[part] = position;
            position += parts[part].bits;
            if (position / 8 > largest)
            {
                return tooLarge(type);
            }
        }
        whole.size = (position + 7) / 8;
    }
    else
    {
        for (const std::size_t part : order)
        {
            const auto [size, alignment] = parts[part].layout;
            const std::uint64_t start = alignTo(whole.size, alignment);
            offsets[part] = start * 8;
            whole.size = start + size;
            whole.alignment = std::max(whole.alignment, alignment);
            if (whole.size > largest)
            {
                return tooLarge(type);
            }
        }
    }
    whole.size = alignTo(whole.size, whole.alignment);
    if (whole.size > largest)
    {
        return tooLarge(type);
    }
    return Entry{.layout = whole, .offsets = offsets};
}

} // namespace blitz
