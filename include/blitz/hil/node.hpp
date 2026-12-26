#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/handle.hpp"
#include "blitz/base/stringInterner.hpp"
#include "blitz/types/typeTable.hpp"

#include <cstdint>

namespace blitz::hil
{

// An expression or a statement. Statements have the type `void`, or `never` if nothing after
// them can run.
using Node = Handle<struct NodeTag>;
// A variable or parameter of a function.
using Local = Handle<struct LocalTag>;
// A loop that `break` and `continue` can name.
using Loop = Handle<struct LoopTag>;
// A function or global of the module.
using Symbol = Handle<struct HilSymbolTag>;

// The comments list the children. `number` and `detail` are members of NodeData.
enum class NodeKind : std::uint8_t
{
    Invalid, // An error was reported here. No valid body has one.
    Empty,   // A child that was left out.

    // Values. The first six can be without a type until something asks for one.
    Integer,  // number: position in the list of integers
    Float,    // number: position in the list of floats
    Null,     //
    Uninit,   // Any value.
    List,     // {1, 2}: the values, or Named nodes
    CaseName, // .circle(2): the arguments. number: Name
    Named,    // .x = 1 in a List: the value. number: Name
    Bool,     // number: 0 or 1
    Text,     // number: Name
    Zero,     // The value with all bytes zero.

    // Places that can be assigned to, if what they belong to can.
    Variable, // number: Local
    Global,   // number: Symbol
    Deref,    // pointer
    Member,   // struct, union, tuple or slice. number: position of the member
    Element,  // array, slice, vector or pointer; index

    // Operations
    Function,  // number: Symbol
    Unary,     // operand. detail: UnaryOperator
    Binary,    // left, right. detail: BinaryOperator
    Compare,   // left, right. detail: Comparison
    And,       // left, right
    Or,        // left, right
    Convert,   // operand. detail: Conversion
    AddressOf, // place
    SliceOf,   // array, slice or pointer to an array; start or Empty; end or Empty
    Make,      // all members of a struct, tuple, array or vector. number: field of a union
    MakeCase,  // payload, if the case has one. number: position of the case
    Call,      // function, arguments
    Select,    // condition, value if true, value if false
    Is,        // value, Variable nodes for its parts. number: position of the case, or NotNull
    Try,       // error result
    Catch,     // error result; handler; Variable node for the error, if named
    Rule,      // expression. detail: RuleKind
    Builtin,   // operands. detail: BuiltinKind. number: Orders

    // Statements
    Block,       // statements
    Declare,     // initial value, if any. number: Local
    Unpack,      // tuple; Variable nodes
    Assign,      // place, value
    Update,      // place, value. detail: BinaryOperator
    If,          // condition, statement, statement or Empty
    While,       // condition, body. number: Loop
    For,         // start, condition and step, or Empty for each; body. number: Loop
    ForEach,     // Variable node; Variable node for the index or Empty; values; body. number: Loop
    ForRange,    // Variable node; start; end; body. number: Loop
    Switch,      // value; SwitchCase nodes
    SwitchCase,  // labels; body. No labels stand for `else`
    Range,       // first, last. A label of a SwitchCase
    Match,       // variant; MatchCase nodes. Also an expression
    MatchCase,   // Variable nodes for the parts; body. number: position of the case, or ElseCase
    Break,       // number: Loop
    Continue,    // number: Loop
    Fallthrough, //
    Return,      // value, if any
    Defer        // statement
};

inline constexpr std::uint64_t NotNull = ~std::uint64_t{0};
inline constexpr std::uint64_t ElseCase = ~std::uint64_t{0};

enum class UnaryOperator : std::uint8_t
{
    Negate,
    Invert,
    Not
};

enum class BinaryOperator : std::uint8_t
{
    Add,
    Subtract,
    Multiply,
    Divide,
    Remainder,
    And,
    Or,
    Xor,
    ShiftLeft,
    ShiftRight
};

enum class Comparison : std::uint8_t
{
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual
};

enum class Conversion : std::uint8_t
{
    As,          // Keeps the value, or traps.
    Truncate,    // Keeps the low bits.
    Bitcast,     // Keeps all bits.
    Pointer,     // Changes what a pointer points to.
    ToAddress,   // From a pointer to `usize`.
    FromAddress, // From `usize` to a pointer.
    // The rest happen without being written.
    Requalify, // Makes a pointer or slice nullable or const.
    ArrayToSlice,
    ValueToResult,
    ErrorToResult,
    FromNever
};

// What an expression assumes about the operations inside it.
enum class RuleKind : std::uint8_t
{
    Checked,
    Saturating,
    Overflowing, // Its type is a tuple of the value and a `bool`.
    NoWrap,
    Unchecked // Drops bounds checks.
};

enum class BuiltinKind : std::uint8_t
{
    Min,
    Max,
    Abs,
    PopCount,
    LeadingZeros,
    TrailingZeros,
    ByteSwap,
    BitReverse,
    RotateLeft,
    RotateRight,
    MultiplyHigh,
    AddCarry,
    SubtractBorrow,
    Sqrt,
    Fma,
    CopySign,
    Floor,
    Ceil,
    TruncateFraction,
    Round,
    IsNan,
    MemoryCopy,
    MemoryMove,
    MemoryFill,
    VolatileLoad,
    VolatileStore,
    AtomicLoad,
    AtomicStore,
    AtomicAdd,
    AtomicSub,
    AtomicAnd,
    AtomicOr,
    AtomicXor,
    AtomicMin,
    AtomicMax,
    AtomicExchange,
    AtomicCompareExchange,
    Fence,
    Prefetch,
    Assume,
    Unreachable,
    Trap,
    StackAllocate
};

struct NodeData
{
    NodeKind kind = NodeKind::Invalid;
    std::uint8_t detail = 0;
    std::uint16_t depth = 1; // The levels of nodes below it and itself, up to the largest number.
    Type type = {};          // Invalid for literals that have no type yet, and after errors.
    std::uint32_t firstChild = 0;
    std::uint32_t childCount = 0;
    std::uint64_t number = 0;
    SourceLocation location = {};

    template <typename Detail>
    [[nodiscard]] Detail detailAs() const
    {
        return static_cast<Detail>(detail);
    }
};

// Whether the statement or expression can be on the left side of an assignment.
[[nodiscard]] constexpr bool isPlace(NodeKind kind)
{
    return kind >= NodeKind::Variable && kind <= NodeKind::Element;
}

} // namespace blitz::hil
