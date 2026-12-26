#include "blitz/lil/type.hpp"

#include <format>

namespace blitz::lil
{

std::uint32_t Type::elementBits(std::uint32_t pointerBits) const
{
    switch (typeKind)
    {
    case TypeKind::Int:
        return detail;
    case TypeKind::Float:
        return floatFormat(floatKind()).bits;
    case TypeKind::Pointer:
        return pointerBits;
    case TypeKind::None:
        break;
    }
    return 0;
}

std::string Type::toString() const
{
    std::string text = isVector() ? std::format("<{}{}>", lanes, scalable ? "n" : "") : "";
    switch (typeKind)
    {
    case TypeKind::Int:
        return text + std::format("i{}", detail);
    case TypeKind::Float:
        return text.append(floatFormat(floatKind()).name);
    case TypeKind::Pointer:
        return text + (detail == 0 ? "ptr" : std::format("ptr({})", detail));
    case TypeKind::None:
        break;
    }
    return "none";
}

MemoryLayout memoryLayout(Type type, const DataLayout& layout)
{
    if (type.isVector())
    {
        return layout.vector(std::uint64_t{type.laneCount()} *
                             type.elementBits(layout.pointerBits()));
    }
    switch (type.kind())
    {
    case TypeKind::Int:
        return layout.integer(type.intWidth());
    case TypeKind::Float:
        return layout.floatingPoint(type.floatKind());
    case TypeKind::Pointer:
        return layout.pointer();
    case TypeKind::None:
        break;
    }
    return {0, 1};
}

std::uint64_t accessSize(Type type, const DataLayout& layout)
{
    if (type.isVector() || type.isFloat())
    {
        const std::uint64_t bits =
            std::uint64_t{type.laneCount()} * type.elementBits(layout.pointerBits());
        return (bits + 7) / 8;
    }
    return memoryLayout(type, layout).size;
}

} // namespace blitz::lil
