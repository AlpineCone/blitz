#pragma once

#include "blitz/lil/type.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace blitz::lil
{

// Every LIL operation. docs/lil.md defines what each one means.
enum class Opcode : std::uint8_t
{
    Erased, // A removed instruction. It is never part of a function.

    // Integers
    Add,
    Sub,
    Mul,
    AddTrapS,
    AddTrapU,
    SubTrapS,
    SubTrapU,
    MulTrapS,
    MulTrapU,
    AddSatS,
    AddSatU,
    SubSatS,
    SubSatU,
    MulSatS,
    MulSatU,
    AddOverflowS,
    AddOverflowU,
    SubOverflowS,
    SubOverflowU,
    MulOverflowS,
    MulOverflowU,
    AddCarry,
    SubBorrow,
    MulWideS,
    MulWideU,
    DivS,
    DivU,
    RemS,
    RemU,
    Abs,
    MinS,
    MinU,
    MaxS,
    MaxU,

    // Bits
    And,
    Or,
    Xor,
    Shl,
    ShrS,
    ShrU,
    RotL,
    RotR,
    FunnelL,
    FunnelR,
    PopCount,
    Clz,
    Ctz,
    ByteSwap,
    BitReverse,

    // Comparisons
    Compare,
    FCompare,

    // Floats
    FAdd,
    FSub,
    FMul,
    FDiv,
    FRem,
    Fma,
    FSqrt,
    FNeg,
    FAbs,
    FCopySign,
    FRound,
    FMin,
    FMax,
    FMinNum,
    FMaxNum,
    FClass,

    // Conversions
    Trunc,
    SExt,
    ZExt,
    FConvert,
    IToFS,
    IToFU,
    FToIS,
    FToIU,
    FToITrapS,
    FToITrapU,
    Bitcast,
    PtrAddr,
    PtrExpose,
    PtrFromInt,

    // Selection and vectors
    Select,
    Freeze,
    Splat,
    Extract,
    Insert,
    Shuffle,
    Reduce,
    VScale,

    // Memory
    Load,
    Store,
    LoadMasked,
    StoreMasked,
    LoadGather,
    StoreScatter,
    MemCopy,
    MemMove,
    MemFill,
    StackAlloc,
    StackSave,
    StackRestore,
    LifetimeStart,
    LifetimeEnd,
    Prefetch,
    PrefetchWrite,
    PtrAdd,
    TlsAddr,

    // Atomics
    AtomicLoad,
    AtomicStore,
    AtomicRmw,
    AtomicCas,
    Fence,

    // Calls and hints
    Call,
    CallIndirect,
    Assume,

    // Ends of blocks
    Jump,
    Branch,
    Switch,
    Return,
    TailCall,
    TailCallIndirect,
    Invoke,
    InvokeIndirect,
    Unwind,
    Trap,
    Unreachable
};

inline constexpr std::size_t OpcodeCount = static_cast<std::size_t>(Opcode::Unreachable) + 1;

enum class Flag : std::uint32_t
{
    NoUnsignedWrap = 1U << 0,
    NoSignedWrap = 1U << 1,
    Exact = 1U << 2,
    Unchecked = 1U << 3,
    InRange = 1U << 4,
    NonZero = 1U << 5,
    NonNegative = 1U << 6,
    Inbounds = 1U << 7,
    Volatile = 1U << 8,
    Weak = 1U << 9,
    NoNan = 1U << 10,
    NoInfinity = 1U << 11,
    NoSignedZero = 1U << 12,
    Contract = 1U << 13,
    Reassociate = 1U << 14,
    Reciprocal = 1U << 15,
    Approximate = 1U << 16,
    Frozen = 1U << 17
};

// A set of flags.
class Flags
{
public:
    constexpr Flags() = default;

    constexpr Flags(Flag flag) : bits(static_cast<std::uint32_t>(flag)) {}

    [[nodiscard]] constexpr bool has(Flag flag) const
    {
        return (bits & static_cast<std::uint32_t>(flag)) != 0;
    }

    [[nodiscard]] constexpr bool contains(Flags other) const { return (other.bits & ~bits) == 0; }

    [[nodiscard]] constexpr bool empty() const { return bits == 0; }

    friend constexpr Flags operator|(Flags left, Flags right)
    {
        left.bits |= right.bits;
        return left;
    }

    constexpr Flags& operator|=(Flags other) { return *this = *this | other; }

    friend constexpr bool operator==(Flags, Flags) = default;

private:
    std::uint32_t bits = 0;
};

constexpr Flags operator|(Flag left, Flag right)
{
    return Flags(left) | Flags(right);
}

inline constexpr Flags FastFlags = Flags(Flag::NoNan) | Flag::NoInfinity | Flag::NoSignedZero |
                                   Flag::Contract | Flag::Reassociate | Flag::Reciprocal |
                                   Flag::Approximate;

enum class IntPredicate : std::uint8_t
{
    Equal,
    NotEqual,
    LessS,
    LessEqualS,
    GreaterS,
    GreaterEqualS,
    LessU,
    LessEqualU,
    GreaterU,
    GreaterEqualU
};

enum class FloatPredicate : std::uint8_t
{
    OrderedEqual,
    OrderedNotEqual,
    OrderedLess,
    OrderedLessEqual,
    OrderedGreater,
    OrderedGreaterEqual,
    UnorderedEqual,
    UnorderedNotEqual,
    UnorderedLess,
    UnorderedLessEqual,
    UnorderedGreater,
    UnorderedGreaterEqual,
    Ordered,
    Unordered
};

// How a reduction or an atomic read-modify-write combines two values.
enum class CombineKind : std::uint8_t
{
    Add,
    And,
    Or,
    Xor,
    MinS,
    MinU,
    MaxS,
    MaxU,
    FAdd,
    FMin,
    FMax,
    Mul, // The next four are for reductions only.
    FMul,
    FMinNum,
    FMaxNum,
    Exchange, // The rest are for atomics only.
    Sub,
    Nand,
    FSub
};

enum class TrapReason : std::uint8_t
{
    Explicit,
    Overflow,
    DivideByZero,
    Conversion,
    Bounds,
    Null,
    Unwind
};

enum class Ordering : std::uint8_t
{
    Relaxed,
    Acquire,
    Release,
    AcquireRelease,
    SequentiallyConsistent
};

// One bit for each kind of float, for the `fclass` operation.
enum class FloatClass : std::uint16_t
{
    SignalingNan = 1U << 0,
    QuietNan = 1U << 1,
    NegativeInfinity = 1U << 2,
    NegativeNormal = 1U << 3,
    NegativeSubnormal = 1U << 4,
    NegativeZero = 1U << 5,
    PositiveZero = 1U << 6,
    PositiveSubnormal = 1U << 7,
    PositiveNormal = 1U << 8,
    PositiveInfinity = 1U << 9
};

inline constexpr std::size_t FloatClassCount = 10;

// What the `detail` byte of an instruction holds.
enum class DetailKind : std::uint8_t
{
    None,
    IntPredicate,
    FloatPredicate,
    Reduction,
    AtomicUpdate,
    Rounding,
    TrapReason
};

// Which types may appear in the name of an operation.
enum class TypeClass : std::uint8_t
{
    None, // The operation has no type.
    Any,
    Int,
    Float,
    Pointer,
    IntOrPointer
};

enum class VectorRule : std::uint8_t
{
    Allowed,
    Required,
    Forbidden
};

// How the type of an operand or result follows from the type T in the operation's name.
enum class TypeRule : std::uint8_t
{
    None,      // There is no such operand.
    Same,      // T
    Element,   // One lane of T
    Bool,      // i1
    Mask,      // i1, or a vector of i1 with the lanes of T
    Condition, // Bool or Mask
    Index,     // An integer as wide as a pointer, with the lanes of T
    Size,      // An integer as wide as a pointer
    Byte,      // i8
    Pointer,   // A pointer into any address space
    Pointers,  // A vector of pointers with the lanes of T
    Free       // Checked separately for each operation.
};

enum class Trait : std::uint8_t
{
    Ordered = 1U << 0,    // Has effects or depends on them, so it stays in place.
    Terminator = 1U << 1, // Ends a block.
    Variable = 1U << 2,   // Has any number of operands or results.
    Commutative = 1U << 3,
    HasAlignment = 1U << 4,
    MayTrap = 1U << 5
};

struct OperationInfo
{
    Opcode opcode;
    std::string_view name;
    TypeClass typeClass = TypeClass::None;
    VectorRule vectors = VectorRule::Allowed;
    DetailKind detail = DetailKind::None;
    std::uint8_t traits = 0;
    Flags flags = {}; // The flags the operation accepts.
    TypeRule operands[3] = {};
    TypeRule results[2] = {};

    [[nodiscard]] constexpr bool has(Trait trait) const
    {
        return (traits & static_cast<std::uint8_t>(trait)) != 0;
    }

    [[nodiscard]] constexpr bool isPure() const { return !has(Trait::Ordered); }

    [[nodiscard]] constexpr std::size_t operandCount() const
    {
        return operands[0] == TypeRule::None   ? 0
               : operands[1] == TypeRule::None ? 1
               : operands[2] == TypeRule::None ? 2
                                               : 3;
    }

    [[nodiscard]] constexpr std::size_t resultCount() const
    {
        return results[0] == TypeRule::None ? 0 : results[1] == TypeRule::None ? 1 : 2;
    }
};

[[nodiscard]] const OperationInfo& operationInfo(Opcode opcode);

// The type that a rule asks for, or an invalid type when it allows several.
[[nodiscard]] Type typeForRule(TypeRule rule, Type type, std::uint32_t pointerBits);

// Whether the type may stand in the name of the operation.
[[nodiscard]] bool acceptsType(const OperationInfo& info, Type type);

// The words that the detail can be, in the order of its enum.
[[nodiscard]] std::span<const std::string_view> detailNames(DetailKind kind);
[[nodiscard]] std::span<const std::string_view> orderingNames();
[[nodiscard]] std::span<const std::string_view> floatClassNames();

struct NamedOperation
{
    Opcode opcode;
    std::uint8_t detail;
};

// Finds an operation by its full name without type and flags, such as `cmp.lt.u`.
[[nodiscard]] std::optional<NamedOperation> findOperation(std::string_view name);
[[nodiscard]] std::string operationName(Opcode opcode, std::uint8_t detail);

[[nodiscard]] std::optional<Flags> findFlag(std::string_view name);
// Writes the flags the way they follow an operation, such as `.nuw.nsw`.
[[nodiscard]] std::string toString(Flags flags);

[[nodiscard]] IntPredicate swapOperands(IntPredicate predicate); // a < b becomes b > a.
[[nodiscard]] IntPredicate negate(IntPredicate predicate);       // a < b becomes a >= b.
[[nodiscard]] FloatPredicate swapOperands(FloatPredicate predicate);
[[nodiscard]] FloatPredicate negate(FloatPredicate predicate);

} // namespace blitz::lil
