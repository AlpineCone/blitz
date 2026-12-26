#pragma once

#include "blitz/base/floatValue.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/base/wideInt.hpp"
#include "blitz/lil/function.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace blitz::lil
{

// The allocation that a pointer belongs to. Numbers from `FirstAllocation` upward are given out
// by the interpreter's memory.
using Origin = std::uint32_t;

inline constexpr Origin NoOrigin = 0;      // Integers, and pointers that may access nothing.
inline constexpr Origin ExposedOrigin = 1; // Pointers made from integers.
inline constexpr Origin FirstAllocation = 2;

// One integer, float or pointer. Floats and pointers are kept as their bits.
struct Scalar
{
    WideInt bits;
    Origin origin = NoOrigin;
    bool isPoison = false;

    static Scalar poison(std::uint32_t width)
    {
        return {.bits = WideInt::zero(width), .isPoison = true};
    }

    friend bool operator==(const Scalar&, const Scalar&) = default;
};

// A value while a program runs: a scalar, or the lanes of a vector.
class RuntimeValue
{
public:
    RuntimeValue() = default;

    RuntimeValue(Type ownType, SmallVector<Scalar, 1> ownLanes)
        : type(ownType), lanes(std::move(ownLanes))
    {}

    RuntimeValue(Type ownType, Scalar value) : type(ownType), lanes{std::move(value)} {}

    static RuntimeValue integer(std::uint32_t width, std::int64_t value)
    {
        return integer(WideInt::fromSigned(width, value));
    }

    static RuntimeValue integer(const WideInt& value)
    {
        return {Type::integer(value.width()), Scalar{.bits = value}};
    }

    static RuntimeValue floatingPoint(const FloatValue& value)
    {
        return {Type::floatingPoint(value.kind()), Scalar{.bits = value.toBits()}};
    }

    // The first lane, for scalars.
    [[nodiscard]] const Scalar& scalar() const { return lanes[0]; }

    [[nodiscard]] FloatValue floatAt(std::size_t lane) const
    {
        return FloatValue::fromBits(type.floatKind(), lanes[lane].bits);
    }

    // Written like a constant in the text form, with its type.
    [[nodiscard]] std::string toString() const;

    friend bool operator==(const RuntimeValue&, const RuntimeValue&) = default;

    Type type;
    SmallVector<Scalar, 1> lanes;
};

enum class EvaluationStatus : std::uint8_t
{
    Done,
    Trapped,
    Undefined
};

struct Evaluation
{
    EvaluationStatus status = EvaluationStatus::Done;
    TrapReason reason = TrapReason::Explicit; // When it trapped.
    std::string_view message = {};            // Why it is undefined.
};

// Whether `evaluate` handles the operation: all pure ones, and integer operations that trap.
[[nodiscard]] bool canEvaluate(Opcode opcode);

// Computes the results of an operation from its operands. This is the only implementation of
// LIL arithmetic: the interpreter runs programs with it and the optimizer folds constants with
// it. `ptr.add` ignores its `inbounds` flag, because only the interpreter knows allocations.
Evaluation evaluate(const Function& function, Instruction instruction,
                    std::span<const RuntimeValue* const> operands, std::uint32_t vectorScale,
                    SmallVector<RuntimeValue, 2>& results);

// Combines two values of a scalar type for reductions and atomic updates.
[[nodiscard]] Scalar combine(CombineKind kind, Type type, const Scalar& left, const Scalar& right);

} // namespace blitz::lil
