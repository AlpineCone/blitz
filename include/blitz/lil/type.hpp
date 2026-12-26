#pragma once

#include "blitz/base/assert.hpp"
#include "blitz/base/floatValue.hpp"
#include "blitz/base/hash.hpp"
#include "blitz/base/wideInt.hpp"
#include "blitz/target/dataLayout.hpp"

#include <cstdint>
#include <string>

namespace blitz::lil
{

enum class TypeKind : std::uint8_t
{
    None, // Not a type. Marks something absent.
    Int,
    Float,
    Pointer
};

// A LIL type describes itself completely in 8 bytes. There is no type table, so threads that
// work on different functions share nothing.
class Type
{
public:
    constexpr Type() = default;

    static constexpr Type integer(std::uint32_t width)
    {
        check(width >= 1 && width <= MaxIntBits, "integer width out of range");
        return {TypeKind::Int, static_cast<std::uint16_t>(width)};
    }

    static constexpr Type boolean() { return integer(1); }

    static constexpr Type floatingPoint(FloatKind kind)
    {
        return {TypeKind::Float, static_cast<std::uint16_t>(kind)};
    }

    static constexpr Type pointer(std::uint16_t addressSpace = 0)
    {
        return {TypeKind::Pointer, addressSpace};
    }

    // A scalable vector has `lanes` times a factor that the processor fixes.
    static constexpr Type vector(Type element, std::uint32_t lanes, bool scalable = false)
    {
        check(element.isScalar() && lanes > 0, "a vector needs scalar elements and a lane");
        element.lanes = lanes;
        element.scalable = scalable;
        return element;
    }

    [[nodiscard]] constexpr bool isValid() const { return typeKind != TypeKind::None; }

    [[nodiscard]] constexpr bool isVector() const { return lanes != 0; }

    [[nodiscard]] constexpr bool isScalable() const { return scalable; }

    [[nodiscard]] constexpr bool isScalar() const { return isValid() && !isVector(); }

    // The kind of the type itself, or of each lane of a vector.
    [[nodiscard]] constexpr TypeKind kind() const { return typeKind; }

    [[nodiscard]] constexpr bool holdsInts() const { return typeKind == TypeKind::Int; }

    [[nodiscard]] constexpr bool holdsFloats() const { return typeKind == TypeKind::Float; }

    [[nodiscard]] constexpr bool holdsPointers() const { return typeKind == TypeKind::Pointer; }

    [[nodiscard]] constexpr bool isInt() const { return holdsInts() && !isVector(); }

    [[nodiscard]] constexpr bool isFloat() const { return holdsFloats() && !isVector(); }

    [[nodiscard]] constexpr bool isPointer() const { return holdsPointers() && !isVector(); }

    [[nodiscard]] constexpr bool isBool() const { return isInt() && detail == 1; }

    // The next three describe each lane of a vector.
    [[nodiscard]] constexpr std::uint32_t intWidth() const
    {
        check(holdsInts(), "not an integer type");
        return detail;
    }

    [[nodiscard]] constexpr FloatKind floatKind() const
    {
        check(holdsFloats(), "not a float type");
        return static_cast<FloatKind>(detail);
    }

    [[nodiscard]] constexpr std::uint16_t addressSpace() const
    {
        check(holdsPointers(), "not a pointer type");
        return detail;
    }

    // One for a scalar. For a scalable vector, the number that the factor multiplies.
    [[nodiscard]] constexpr std::uint32_t laneCount() const { return lanes == 0 ? 1 : lanes; }

    // The lane type of a vector. A scalar is its own element.
    [[nodiscard]] constexpr Type element() const { return {typeKind, detail}; }

    // A type with the same lanes as this one and other elements.
    [[nodiscard]] constexpr Type withElement(Type element) const
    {
        element.lanes = lanes;
        element.scalable = scalable;
        return element;
    }

    // The size of a scalar, or of one lane.
    [[nodiscard]] std::uint32_t elementBits(std::uint32_t pointerBits) const;

    [[nodiscard]] std::string toString() const;

    friend constexpr bool operator==(Type, Type) = default;

    friend constexpr std::uint64_t hashValue(Type type)
    {
        return mixHash(std::uint64_t{type.lanes} << 32 | std::uint64_t{type.detail} << 16 |
                       static_cast<std::uint64_t>(type.typeKind) << 8 |
                       static_cast<std::uint64_t>(type.scalable));
    }

private:
    constexpr Type(TypeKind wantedKind, std::uint16_t wantedDetail)
        : typeKind(wantedKind), detail(wantedDetail)
    {}

    TypeKind typeKind = TypeKind::None;
    bool scalable = false;
    std::uint16_t detail = 0; // The integer width, float kind or address space.
    std::uint32_t lanes = 0;  // Zero for scalars.
};

static_assert(sizeof(Type) == 8);

// The memory that a value takes. A scalable vector is measured for one unit of its factor.
[[nodiscard]] MemoryLayout memoryLayout(Type type, const DataLayout& layout);

// The bytes that a load or store touches. This excludes the padding of f80 and of vectors.
[[nodiscard]] std::uint64_t accessSize(Type type, const DataLayout& layout);

} // namespace blitz::lil
