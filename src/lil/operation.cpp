#include "blitz/lil/operation.hpp"

#include "blitz/base/hashMap.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace blitz::lil
{
namespace
{

using enum Opcode;
using TypeClass::Any;
using TypeClass::Float;
using TypeClass::Int;
using TypeClass::IntOrPointer;
using enum TypeRule;

constexpr std::uint8_t traits(std::initializer_list<Trait> list)
{
    std::uint8_t bits = 0;
    for (const Trait trait : list)
    {
        bits = static_cast<std::uint8_t>(bits | static_cast<std::uint8_t>(trait));
    }
    return bits;
}

constexpr std::uint8_t OrderedOnly = traits({Trait::Ordered});
constexpr std::uint8_t Commutes = traits({Trait::Commutative});
constexpr std::uint8_t Traps = traits({Trait::Ordered, Trait::MayTrap});
constexpr std::uint8_t TrapsCommutes = traits({Trait::Ordered, Trait::MayTrap, Trait::Commutative});
constexpr std::uint8_t Accesses = traits({Trait::Ordered, Trait::HasAlignment});
constexpr std::uint8_t Calls = traits({Trait::Ordered, Trait::Variable});
constexpr std::uint8_t Ends = traits({Trait::Ordered, Trait::Terminator, Trait::Variable});

constexpr Flags Wraps = Flag::NoUnsignedWrap | Flag::NoSignedWrap;
constexpr Flags Divides = Flag::Exact | Flag::Unchecked;

// The shapes that many operations share.
constexpr OperationInfo unary(Opcode opcode, std::string_view name, TypeClass type,
                              Flags flags = {})
{
    return {.opcode = opcode,
            .name = name,
            .typeClass = type,
            .flags = flags,
            .operands = {Same},
            .results = {Same}};
}

constexpr OperationInfo binary(Opcode opcode, std::string_view name, TypeClass type,
                               std::uint8_t bits = 0, Flags flags = {})
{
    return {.opcode = opcode,
            .name = name,
            .typeClass = type,
            .traits = bits,
            .flags = flags,
            .operands = {Same, Same},
            .results = {Same}};
}

constexpr OperationInfo ternary(Opcode opcode, std::string_view name, TypeClass type,
                                Flags flags = {})
{
    return {.opcode = opcode,
            .name = name,
            .typeClass = type,
            .flags = flags,
            .operands = {Same, Same, Same},
            .results = {Same}};
}

constexpr OperationInfo twoResults(Opcode opcode, std::string_view name, TypeRule second,
                                   std::uint8_t bits = 0)
{
    return {.opcode = opcode,
            .name = name,
            .typeClass = Int,
            .traits = bits,
            .operands = {Same, Same},
            .results = {Same, second}};
}

constexpr OperationInfo convert(Opcode opcode, std::string_view name, TypeClass type,
                                Flags flags = {}, std::uint8_t bits = 0)
{
    return {.opcode = opcode,
            .name = name,
            .typeClass = type,
            .traits = bits,
            .flags = flags,
            .operands = {Free},
            .results = {Same}};
}

// An operation without a type, a detail or a result.
constexpr OperationInfo effect(Opcode opcode, std::string_view name, TypeRule first = None,
                               TypeRule second = None, TypeRule third = None,
                               std::uint8_t bits = OrderedOnly)
{
    return {.opcode = opcode, .name = name, .traits = bits, .operands = {first, second, third}};
}

constexpr std::array<OperationInfo, OpcodeCount> Operations = {{
    {.opcode = Erased, .name = "erased"},

    binary(Add, "add", Int, Commutes, Wraps),
    binary(Sub, "sub", Int, 0, Wraps),
    binary(Mul, "mul", Int, Commutes, Wraps),
    binary(AddTrapS, "add.trap.s", Int, TrapsCommutes),
    binary(AddTrapU, "add.trap.u", Int, TrapsCommutes),
    binary(SubTrapS, "sub.trap.s", Int, Traps),
    binary(SubTrapU, "sub.trap.u", Int, Traps),
    binary(MulTrapS, "mul.trap.s", Int, TrapsCommutes),
    binary(MulTrapU, "mul.trap.u", Int, TrapsCommutes),
    binary(AddSatS, "add.sat.s", Int, Commutes),
    binary(AddSatU, "add.sat.u", Int, Commutes),
    binary(SubSatS, "sub.sat.s", Int),
    binary(SubSatU, "sub.sat.u", Int),
    binary(MulSatS, "mul.sat.s", Int, Commutes),
    binary(MulSatU, "mul.sat.u", Int, Commutes),
    twoResults(AddOverflowS, "add.overflow.s", Mask, Commutes),
    twoResults(AddOverflowU, "add.overflow.u", Mask, Commutes),
    twoResults(SubOverflowS, "sub.overflow.s", Mask),
    twoResults(SubOverflowU, "sub.overflow.u", Mask),
    twoResults(MulOverflowS, "mul.overflow.s", Mask, Commutes),
    twoResults(MulOverflowU, "mul.overflow.u", Mask, Commutes),
    {.opcode = AddCarry,
     .name = "add.carry",
     .typeClass = Int,
     .traits = Commutes,
     .operands = {Same, Same, Mask},
     .results = {Same, Mask}},
    {.opcode = SubBorrow,
     .name = "sub.borrow",
     .typeClass = Int,
     .operands = {Same, Same, Mask},
     .results = {Same, Mask}},
    twoResults(MulWideS, "mul.wide.s", Same, Commutes),
    twoResults(MulWideU, "mul.wide.u", Same, Commutes),
    binary(DivS, "div.s", Int, Traps, Divides),
    binary(DivU, "div.u", Int, Traps, Divides),
    binary(RemS, "rem.s", Int, Traps, Flag::Unchecked),
    binary(RemU, "rem.u", Int, Traps, Flag::Unchecked),
    unary(Abs, "abs", Int, Flag::NoSignedWrap),
    binary(MinS, "min.s", Int, Commutes),
    binary(MinU, "min.u", Int, Commutes),
    binary(MaxS, "max.s", Int, Commutes),
    binary(MaxU, "max.u", Int, Commutes),

    binary(And, "and", Int, Commutes),
    binary(Or, "or", Int, Commutes),
    binary(Xor, "xor", Int, Commutes),
    binary(Shl, "shl", Int, 0, Wraps | Flag::InRange),
    binary(ShrS, "shr.s", Int, 0, Flag::Exact | Flag::InRange),
    binary(ShrU, "shr.u", Int, 0, Flag::Exact | Flag::InRange),
    binary(RotL, "rotl", Int),
    binary(RotR, "rotr", Int),
    ternary(FunnelL, "funnel.l", Int),
    ternary(FunnelR, "funnel.r", Int),
    unary(PopCount, "popcount", Int),
    unary(Clz, "clz", Int, Flag::NonZero),
    unary(Ctz, "ctz", Int, Flag::NonZero),
    unary(ByteSwap, "byteswap", Int),
    unary(BitReverse, "bitreverse", Int),

    {.opcode = Compare,
     .name = "cmp",
     .typeClass = IntOrPointer,
     .detail = DetailKind::IntPredicate,
     .operands = {Same, Same},
     .results = {Mask}},
    {.opcode = FCompare,
     .name = "fcmp",
     .typeClass = Float,
     .detail = DetailKind::FloatPredicate,
     .flags = Flag::NoNan | Flag::NoInfinity,
     .operands = {Same, Same},
     .results = {Mask}},

    binary(FAdd, "fadd", Float, Commutes, FastFlags),
    binary(FSub, "fsub", Float, 0, FastFlags),
    binary(FMul, "fmul", Float, Commutes, FastFlags),
    binary(FDiv, "fdiv", Float, 0, FastFlags),
    binary(FRem, "frem", Float, 0, FastFlags),
    ternary(Fma, "fma", Float, FastFlags),
    unary(FSqrt, "fsqrt", Float, FastFlags),
    unary(FNeg, "fneg", Float),
    unary(FAbs, "fabs", Float),
    binary(FCopySign, "fcopysign", Float),
    {.opcode = FRound,
     .name = "fround",
     .typeClass = Float,
     .detail = DetailKind::Rounding,
     .flags = FastFlags,
     .operands = {Same},
     .results = {Same}},
    binary(FMin, "fmin", Float, Commutes, FastFlags),
    binary(FMax, "fmax", Float, Commutes, FastFlags),
    binary(FMinNum, "fmin.num", Float, Commutes, FastFlags),
    binary(FMaxNum, "fmax.num", Float, Commutes, FastFlags),
    {.opcode = FClass, .name = "fclass", .typeClass = Float, .operands = {Same}, .results = {Mask}},

    convert(Trunc, "trunc", Int, Wraps),
    convert(SExt, "sext", Int),
    convert(ZExt, "zext", Int, Flag::NonNegative),
    convert(FConvert, "fconvert", Float, FastFlags),
    convert(IToFS, "itof.s", Float),
    convert(IToFU, "itof.u", Float),
    convert(FToIS, "ftoi.s", Int, Flag::InRange),
    convert(FToIU, "ftoi.u", Int, Flag::InRange),
    convert(FToITrapS, "ftoi.trap.s", Int, {}, Traps),
    convert(FToITrapU, "ftoi.trap.u", Int, {}, Traps),
    convert(Bitcast, "bitcast", Any),
    convert(PtrAddr, "ptr.addr", Int),
    convert(PtrExpose, "ptr.expose", Int, {}, OrderedOnly),
    {.opcode = PtrFromInt,
     .name = "ptr.fromint",
     .typeClass = TypeClass::Pointer,
     .operands = {Index},
     .results = {Same}},

    {.opcode = Select,
     .name = "select",
     .typeClass = Any,
     .operands = {Condition, Same, Same},
     .results = {Same}},
    unary(Freeze, "freeze", Any),
    {.opcode = Splat,
     .name = "splat",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .operands = {Element},
     .results = {Same}},
    {.opcode = Extract,
     .name = "extract",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .operands = {Same, Size},
     .results = {Element}},
    {.opcode = Insert,
     .name = "insert",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .operands = {Same, Element, Size},
     .results = {Same}},
    {.opcode = Shuffle,
     .name = "shuffle",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .operands = {Free, Free},
     .results = {Same}},
    {.opcode = Reduce,
     .name = "reduce",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .detail = DetailKind::Reduction,
     .flags = FastFlags,
     .operands = {Same},
     .results = {Element}},
    {.opcode = VScale,
     .name = "vscale",
     .typeClass = Int,
     .vectors = VectorRule::Forbidden,
     .results = {Same}},

    {.opcode = Load,
     .name = "load",
     .typeClass = Any,
     .traits = Accesses,
     .flags = Flag::Volatile | Flag::Frozen,
     .operands = {TypeRule::Pointer},
     .results = {Same}},
    {.opcode = Store,
     .name = "store",
     .typeClass = Any,
     .traits = Accesses,
     .flags = Flag::Volatile,
     .operands = {Same, TypeRule::Pointer}},
    {.opcode = LoadMasked,
     .name = "load.masked",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .traits = Accesses,
     .operands = {TypeRule::Pointer, Mask, Same},
     .results = {Same}},
    {.opcode = StoreMasked,
     .name = "store.masked",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .traits = Accesses,
     .operands = {Same, TypeRule::Pointer, Mask}},
    {.opcode = LoadGather,
     .name = "load.gather",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .traits = Accesses,
     .operands = {Pointers, Mask, Same},
     .results = {Same}},
    {.opcode = StoreScatter,
     .name = "store.scatter",
     .typeClass = Any,
     .vectors = VectorRule::Required,
     .traits = Accesses,
     .operands = {Same, Pointers, Mask}},
    effect(MemCopy, "mem.copy", TypeRule::Pointer, TypeRule::Pointer, Size, Accesses),
    effect(MemMove, "mem.move", TypeRule::Pointer, TypeRule::Pointer, Size, Accesses),
    effect(MemFill, "mem.fill", TypeRule::Pointer, Byte, Size, Accesses),
    {.opcode = StackAlloc,
     .name = "stack.alloc",
     .traits = Accesses,
     .operands = {Size},
     .results = {TypeRule::Pointer}},
    {.opcode = StackSave,
     .name = "stack.save",
     .traits = OrderedOnly,
     .results = {TypeRule::Pointer}},
    effect(StackRestore, "stack.restore", TypeRule::Pointer),
    effect(LifetimeStart, "lifetime.start", TypeRule::Pointer),
    effect(LifetimeEnd, "lifetime.end", TypeRule::Pointer),
    effect(Prefetch, "prefetch", TypeRule::Pointer),
    effect(PrefetchWrite, "prefetch.write", TypeRule::Pointer),
    {.opcode = PtrAdd,
     .name = "ptr.add",
     .typeClass = TypeClass::Pointer,
     .flags = Flag::Inbounds,
     .operands = {Same, Index},
     .results = {Same}},
    {.opcode = TlsAddr, .name = "tls.addr", .traits = OrderedOnly, .results = {TypeRule::Pointer}},

    {.opcode = AtomicLoad,
     .name = "atomic.load",
     .typeClass = Any,
     .vectors = VectorRule::Forbidden,
     .traits = OrderedOnly,
     .flags = Flag::Volatile,
     .operands = {TypeRule::Pointer},
     .results = {Same}},
    {.opcode = AtomicStore,
     .name = "atomic.store",
     .typeClass = Any,
     .vectors = VectorRule::Forbidden,
     .traits = OrderedOnly,
     .flags = Flag::Volatile,
     .operands = {Same, TypeRule::Pointer}},
    {.opcode = AtomicRmw,
     .name = "atomic.rmw",
     .typeClass = Any,
     .vectors = VectorRule::Forbidden,
     .detail = DetailKind::AtomicUpdate,
     .traits = OrderedOnly,
     .flags = Flag::Volatile,
     .operands = {TypeRule::Pointer, Same},
     .results = {Same}},
    {.opcode = AtomicCas,
     .name = "atomic.cas",
     .typeClass = Any,
     .vectors = VectorRule::Forbidden,
     .traits = OrderedOnly,
     .flags = Flag::Volatile | Flag::Weak,
     .operands = {TypeRule::Pointer, Same, Same},
     .results = {Same, Bool}},
    effect(Fence, "fence"),

    {.opcode = Call, .name = "call", .traits = Calls},
    {.opcode = CallIndirect, .name = "call.indirect", .traits = Calls},
    effect(Assume, "assume", Bool),

    {.opcode = Jump, .name = "br", .traits = Ends},
    {.opcode = Branch, .name = "br", .traits = Ends},
    {.opcode = Switch,
     .name = "switch",
     .typeClass = Int,
     .vectors = VectorRule::Forbidden,
     .traits = Ends},
    {.opcode = Return, .name = "ret", .traits = Ends},
    {.opcode = TailCall, .name = "ret.call", .traits = Ends},
    {.opcode = TailCallIndirect, .name = "ret.call.indirect", .traits = Ends},
    {.opcode = Invoke, .name = "invoke", .traits = Ends},
    {.opcode = InvokeIndirect, .name = "invoke.indirect", .traits = Ends},
    effect(Unwind, "unwind", TypeRule::Pointer, None, None,
           traits({Trait::Ordered, Trait::Terminator})),
    {.opcode = Trap,
     .name = "trap",
     .detail = DetailKind::TrapReason,
     .traits = traits({Trait::Ordered, Trait::Terminator})},
    {.opcode = Unreachable,
     .name = "unreachable",
     .traits = traits({Trait::Ordered, Trait::Terminator})},
}};

static_assert([]
{
    for (std::size_t index = 0; index < Operations.size(); ++index)
    {
        if (static_cast<std::size_t>(Operations[index].opcode) != index)
        {
            return false;
        }
    }
    return true;
}(), "the operation table must follow the order of Opcode");

constexpr std::string_view IntPredicateNames[] = {"eq",   "ne",   "lt.s", "le.s", "gt.s",
                                                  "ge.s", "lt.u", "le.u", "gt.u", "ge.u"};
constexpr std::string_view FloatPredicateNames[] = {"oeq", "one", "olt", "ole", "ogt",
                                                    "oge", "ueq", "une", "ult", "ule",
                                                    "ugt", "uge", "ord", "uno"};
constexpr std::string_view CombineNames[] = {
    "add",  "and", "or",   "xor",      "min.s",    "min.u",    "max.s", "max.u", "fadd", "fmin",
    "fmax", "mul", "fmul", "fmin.num", "fmax.num", "exchange", "sub",   "nand",  "fsub"};
constexpr std::string_view RoundingNames[] = {"even", "away", "zero", "down", "up"};
constexpr std::string_view TrapNames[] = {"explicit", "overflow", "divideByZero", "conversion",
                                          "bounds",   "null",     "unwind"};
constexpr std::string_view OrderingNames[] = {"relaxed", "acquire", "release", "acqrel", "seqcst"};
constexpr std::string_view FloatClassNames[] = {
    "snan",    "qnan",    "neginf",       "negnormal", "negsubnormal",
    "negzero", "poszero", "possubnormal", "posnormal", "posinf"};
static_assert(std::size(FloatClassNames) == FloatClassCount);

struct FlagName
{
    std::string_view name;
    Flags flags;
};

// `fast` comes first so that printing prefers it over its parts.
constexpr FlagName FlagNames[] = {
    {"fast", FastFlags},           {"nuw", Flag::NoUnsignedWrap},  {"nsw", Flag::NoSignedWrap},
    {"exact", Flag::Exact},        {"unchecked", Flag::Unchecked}, {"inrange", Flag::InRange},
    {"nonzero", Flag::NonZero},    {"nneg", Flag::NonNegative},    {"inbounds", Flag::Inbounds},
    {"volatile", Flag::Volatile},  {"frozen", Flag::Frozen},       {"weak", Flag::Weak},
    {"nnan", Flag::NoNan},         {"ninf", Flag::NoInfinity},     {"nsz", Flag::NoSignedZero},
    {"contract", Flag::Contract},  {"reassoc", Flag::Reassociate}, {"recip", Flag::Reciprocal},
    {"approx", Flag::Approximate},
};

// True when the detail is written with a dot after the name of the operation.
bool isPartOfName(DetailKind kind)
{
    return kind != DetailKind::None && kind != DetailKind::TrapReason;
}

HashMap<std::string_view, NamedOperation> makeNameTable()
{
    static const auto storage = []
    {
        SmallVector<std::string, 0> names;
        for (const OperationInfo& info : Operations)
        {
            for (const std::string_view detail : detailNames(info.detail))
            {
                names.push(std::string(info.name) + "." + std::string(detail));
            }
        }
        return names;
    }();
    HashMap<std::string_view, NamedOperation> table;
    std::size_t next = 0;
    for (const OperationInfo& info : Operations)
    {
        const std::size_t details = detailNames(info.detail).size();
        if (!isPartOfName(info.detail) && info.opcode != Erased)
        {
            table.insert(info.name, {.opcode = info.opcode, .detail = 0});
        }
        for (std::size_t detail = 0; detail < details; ++detail)
        {
            if (isPartOfName(info.detail) && !detailNames(info.detail)[detail].empty())
            {
                table.insert(storage[next + detail],
                             {.opcode = info.opcode, .detail = static_cast<std::uint8_t>(detail)});
            }
        }
        next += details;
    }
    return table;
}

} // namespace

const OperationInfo& operationInfo(Opcode opcode)
{
    return Operations[static_cast<std::size_t>(opcode)];
}

Type typeForRule(TypeRule rule, Type type, std::uint32_t pointerBits)
{
    switch (rule)
    {
    case Same:
        return type;
    case Element:
        return type.element();
    case Bool:
        return Type::boolean();
    case Mask:
        return type.withElement(Type::boolean());
    case Index:
        return type.withElement(Type::integer(pointerBits));
    case Size:
        return Type::integer(pointerBits);
    case Byte:
        return Type::integer(8);
    case TypeRule::None:
    case Condition:
    case TypeRule::Pointer:
    case Pointers:
    case Free:
        break;
    }
    return {};
}

bool acceptsType(const OperationInfo& info, Type type)
{
    if (type.isVector() ? info.vectors == VectorRule::Forbidden
                        : info.vectors == VectorRule::Required)
    {
        return false;
    }
    switch (info.typeClass)
    {
    case TypeClass::None:
        return !type.isValid();
    case Any:
        return type.isValid();
    case Int:
        return type.holdsInts();
    case Float:
        return type.holdsFloats();
    case TypeClass::Pointer:
        return type.holdsPointers();
    case IntOrPointer:
        return type.holdsInts() || type.holdsPointers();
    }
    return false;
}

std::span<const std::string_view> detailNames(DetailKind kind)
{
    // The names that only atomics or only reductions use stand at the end of the list.
    static constexpr std::size_t reductionCount =
        static_cast<std::size_t>(CombineKind::FMaxNum) + 1;
    static constexpr auto atomicNames = []
    {
        std::array<std::string_view, std::size(CombineNames)> names{};
        std::ranges::copy(CombineNames, names.begin());
        for (auto kindIndex = static_cast<std::size_t>(CombineKind::Mul);
             kindIndex < reductionCount; ++kindIndex)
        {
            names[kindIndex] = {};
        }
        return names;
    }();
    switch (kind)
    {
    case DetailKind::None:
        break;
    case DetailKind::IntPredicate:
        return IntPredicateNames;
    case DetailKind::FloatPredicate:
        return FloatPredicateNames;
    case DetailKind::Reduction:
        return std::span(CombineNames).first(reductionCount);
    case DetailKind::AtomicUpdate:
        return atomicNames;
    case DetailKind::Rounding:
        return RoundingNames;
    case DetailKind::TrapReason:
        return TrapNames;
    }
    return {};
}

std::span<const std::string_view> orderingNames()
{
    return OrderingNames;
}

std::span<const std::string_view> floatClassNames()
{
    return FloatClassNames;
}

std::optional<NamedOperation> findOperation(std::string_view name)
{
    static const HashMap<std::string_view, NamedOperation> table = makeNameTable();
    const NamedOperation* found = table.find(name);
    return found != nullptr ? std::optional(*found) : std::nullopt;
}

std::string operationName(Opcode opcode, std::uint8_t detail)
{
    const OperationInfo& info = operationInfo(opcode);
    std::string name(info.name);
    if (isPartOfName(info.detail))
    {
        const std::span<const std::string_view> names = detailNames(info.detail);
        name += '.';
        name += detail < names.size() && !names[detail].empty() ? names[detail] : "invalid";
    }
    return name;
}

std::optional<Flags> findFlag(std::string_view name)
{
    const auto* found = std::ranges::find(FlagNames, name, &FlagName::name);
    return found != std::end(FlagNames) ? std::optional(found->flags) : std::nullopt;
}

std::string toString(Flags flags)
{
    std::string text;
    Flags written;
    for (const FlagName& entry : FlagNames)
    {
        if (flags.contains(entry.flags) && !written.contains(entry.flags))
        {
            text += '.';
            text += entry.name;
            written |= entry.flags;
        }
    }
    return text;
}

IntPredicate swapOperands(IntPredicate predicate)
{
    using enum IntPredicate;
    constexpr IntPredicate swapped[] = {Equal, NotEqual,   GreaterS, GreaterEqualS,
                                        LessS, LessEqualS, GreaterU, GreaterEqualU,
                                        LessU, LessEqualU};
    return swapped[static_cast<std::size_t>(predicate)];
}

IntPredicate negate(IntPredicate predicate)
{
    using enum IntPredicate;
    constexpr IntPredicate negated[] = {NotEqual,   Equal, GreaterEqualS, GreaterS,
                                        LessEqualS, LessS, GreaterEqualU, GreaterU,
                                        LessEqualU, LessU};
    return negated[static_cast<std::size_t>(predicate)];
}

FloatPredicate swapOperands(FloatPredicate predicate)
{
    using enum FloatPredicate;
    constexpr FloatPredicate swapped[] = {OrderedEqual,     OrderedNotEqual,
                                          OrderedGreater,   OrderedGreaterEqual,
                                          OrderedLess,      OrderedLessEqual,
                                          UnorderedEqual,   UnorderedNotEqual,
                                          UnorderedGreater, UnorderedGreaterEqual,
                                          UnorderedLess,    UnorderedLessEqual,
                                          Ordered,          Unordered};
    return swapped[static_cast<std::size_t>(predicate)];
}

FloatPredicate negate(FloatPredicate predicate)
{
    using enum FloatPredicate;
    constexpr FloatPredicate negated[] = {
        UnorderedNotEqual,   UnorderedEqual, UnorderedGreaterEqual, UnorderedGreater,
        UnorderedLessEqual,  UnorderedLess,  OrderedNotEqual,       OrderedEqual,
        OrderedGreaterEqual, OrderedGreater, OrderedLessEqual,      OrderedLess,
        Unordered,           Ordered};
    return negated[static_cast<std::size_t>(predicate)];
}

} // namespace blitz::lil
