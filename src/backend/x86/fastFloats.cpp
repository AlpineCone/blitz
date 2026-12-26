#include "backend/x86/fastGenerator.hpp"

#include <utility>

// Floating point in the fast generator.
namespace blitz::x86
{

using lil::Flag;
using lil::FloatClass;
using lil::FloatPredicate;
using lil::TrapReason;
using enum Signedness;

namespace
{

// The bits of a float type, for work on its encoding.
struct Encoding
{
    unsigned width;
    unsigned fractionBits;

    explicit Encoding(lil::Type type)
        : width(type.floatKind() == FloatKind::F64 ? 64 : 32),
          fractionBits(type.floatKind() == FloatKind::F64 ? 52 : 23)
    {}

    [[nodiscard]] std::uint64_t sign() const { return std::uint64_t{1} << (width - 1); }

    [[nodiscard]] std::uint64_t smallestNormal() const { return std::uint64_t{1} << fractionBits; }

    [[nodiscard]] std::uint64_t infinity() const { return sign() - smallestNormal(); }

    [[nodiscard]] std::uint64_t quietNan() const { return infinity() | smallestNormal() >> 1; }

    // The encoding of a power of two.
    [[nodiscard]] std::uint64_t power(unsigned exponent) const
    {
        const std::uint64_t bias = (std::uint64_t{1} << (width - fractionBits - 2)) - 1;
        return (bias + exponent) << fractionBits;
    }
};

} // namespace

void FastGenerator::generateFloatBinary(Instruction instruction, Form form)
{
    const auto operands = function->operands(instruction);
    const RegisterOrMemory right = operand(operands[1]);
    const Register reg = take(operands[0]);
    encoder.emit(form, floatWidth(typeOf(operands[0])), reg, right);
    defineResult(instruction, reg);
}

void FastGenerator::generateSquareRoot(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const Register reg = take(value);
    encoder.emit(Form::FloatSqrt, floatWidth(typeOf(value)), reg, reg);
    defineResult(instruction, reg);
}

// The x87 unit computes the exact remainder, some exponents at a time.
void FastGenerator::generateFloatRemainder(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Width width = floatWidth(typeOf(operands[0]));
    const bool isDouble = width == Width::Bits64;
    const Form load = isDouble ? Form::X87LoadDouble : Form::X87LoadSingle;
    const Address memory = scratchMemory();
    tracker.reserve(Register::Rax);
    const Register left = use(operands[0]);
    const Register right = use(operands[1]);
    encoder.emitStore(Form::FloatStore, width, memory, right);
    encoder.emit(load, width, memory);
    encoder.emitStore(Form::FloatStore, width, memory, left);
    encoder.emit(load, width, memory);
    const Label again = encoder.newLabel();
    encoder.bind(again);
    encoder.emit(Form::X87Remainder);
    encoder.emit(Form::X87StatusToAx);
    encoder.emitImmediate(Form::TestRmImm, Width::Bits32, Register::Rax, 0x400);
    encoder.jumpIf(Condition::NotEqual, again);
    encoder.emit(isDouble ? Form::X87StoreDouble : Form::X87StoreSingle, width, memory);
    encoder.emit(Form::X87Pop);
    const Register result = newVector();
    encoder.emit(Form::FloatLoad, width, result, memory);
    defineResult(instruction, result);
}

void FastGenerator::generateMultiplyAdd(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Width width = floatWidth(typeOf(operands[0]));
    if (features.has(CpuFeature::Fma))
    {
        const Register left = use(operands[0]);
        const RegisterOrMemory right = operand(operands[1]);
        const Register sum = take(operands[2]);
        encoder.multiplyAdd(width, sum, left, right);
        defineResult(instruction, sum);
        return;
    }
    if (width == Width::Bits64)
    {
        unsupported("`fma.f64` without the processor feature `fma`");
        return;
    }
    // The product of two singles is exact as a double. Rounding the sum to odd, by setting the
    // lowest bit when it is inexact, makes the second rounding give the right result.
    const Register product = newVector();
    const Register addend = newVector();
    const Register sum = newVector();
    const Register error = newVector();
    const Register rest = newVector();
    encoder.emit(Form::FloatConvert, Width::Bits32, product, use(operands[0]));
    encoder.emit(Form::FloatConvert, Width::Bits32, rest, use(operands[1]));
    encoder.emit(Form::FloatMul, Width::Bits64, product, rest);
    encoder.emit(Form::FloatConvert, Width::Bits32, addend, use(operands[2]));
    // error = the exact difference between product + addend and sum.
    copyRegister(sum, product, Width::Bits64);
    encoder.emit(Form::FloatAdd, Width::Bits64, sum, addend);
    copyRegister(rest, sum, Width::Bits64);
    encoder.emit(Form::FloatSub, Width::Bits64, rest, product);
    encoder.emit(Form::FloatSub, Width::Bits64, addend, rest);
    copyRegister(error, sum, Width::Bits64);
    encoder.emit(Form::FloatSub, Width::Bits64, error, rest);
    encoder.emit(Form::FloatSub, Width::Bits64, product, error);
    encoder.emit(Form::FloatAdd, Width::Bits64, addend, product);
    encoder.emit(Form::Xorps, Width::Bits32, error, error);
    const Label done = encoder.newLabel();
    encoder.emit(Form::FloatCompare, Width::Bits64, addend, error);
    // Exact, infinite or NaN.
    encoder.jumpIf(Condition::Parity, done);
    encoder.jumpIf(Condition::Equal, done);
    // The bits move one step towards the exact value unless they are odd already.
    const Register bits = newGeneral();
    const Register direction = newGeneral();
    encoder.emitStore(Form::MovFromVector, Width::Bits64, bits, sum);
    encoder.emitStore(Form::MovFromVector, Width::Bits64, direction, addend);
    encoder.emitImmediate(Form::TestRmImm, Width::Bits8, bits, 1);
    encoder.jumpIf(Condition::NotEqual, done);
    encoder.emit(Form::XorRegRm, Width::Bits64, direction, bits);
    encoder.emitImmediate(Form::SarImm, Width::Bits64, direction, 63);
    encoder.emitImmediate(Form::OrRmImm, Width::Bits64, direction, 1);
    encoder.emit(Form::AddRegRm, Width::Bits64, bits, direction);
    encoder.emit(Form::MovToVector, Width::Bits64, sum, bits);
    encoder.bind(done);
    encoder.emit(Form::FloatConvert, Width::Bits64, sum, sum);
    defineResult(instruction, sum);
}

void FastGenerator::generateSignChange(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const Type type = typeOf(operands[0]);
    const Encoding bits(type);
    const Register mask = newVector();
    loadFloatBits(mask, opcode == Opcode::FNeg ? bits.sign() : bits.sign() - 1, floatWidth(type));
    const Register reg = take(operands[0]);
    if (opcode == Opcode::FCopySign)
    {
        const Register sign = use(operands[1]);
        encoder.emit(Form::Andps, Width::Bits32, reg, mask);
        encoder.emit(Form::Andnps, Width::Bits32, mask, sign);
        encoder.emit(Form::Orps, Width::Bits32, reg, mask);
    }
    else
    {
        encoder.emit(opcode == Opcode::FNeg ? Form::Xorps : Form::Andps, Width::Bits32, reg, mask);
    }
    defineResult(instruction, reg);
}

void FastGenerator::generateRound(Instruction instruction)
{
    enum class Mode : std::uint8_t
    {
        Even,
        Away,
        Zero,
        Down,
        Up
    };
    const Value value = function->operands(instruction)[0];
    const Type type = typeOf(value);
    const Width width = floatWidth(type);
    const Encoding bits(type);
    const auto mode = function->info(instruction).detailAs<Mode>();
    if (features.has(CpuFeature::Sse41))
    {
        const Register reg = take(value);
        int control = mode == Mode::Even ? 0 : mode == Mode::Down ? 1 : mode == Mode::Up ? 2 : 3;
        if (mode == Mode::Away)
        {
            // Adds the largest number below one half, with the same sign, and cuts off.
            const Register half = newVector();
            const Register sign = newVector();
            loadFloatBits(sign, bits.sign(), width);
            loadFloatBits(half, bits.power(0) - bits.smallestNormal() - 1, width);
            encoder.emit(Form::Andps, Width::Bits32, sign, reg);
            encoder.emit(Form::Orps, Width::Bits32, half, sign);
            encoder.emit(Form::FloatAdd, width, reg, half);
        }
        control |= 8; // Does not report inexact results.
        encoder.emitImmediate(Form::FloatRound, width, reg, reg, control);
        defineResult(instruction, reg);
        return;
    }
    // Rounds in the x87 unit, whose control word holds the rounding mode.
    const bool isDouble = width == Width::Bits64;
    const Address memory = scratchMemory();
    const Address oldControl = memory.plus(8);
    const Address newControl = memory.plus(10);
    const Register reg = take(value);
    const Register control = newGeneral();
    Register sign = Register::None;
    if (mode == Mode::Away)
    {
        // Works on the magnitude: the extra precision keeps the sum with one half exact.
        sign = newVector();
        loadFloatBits(sign, bits.sign(), width);
        const Register magnitude = newVector();
        copyRegister(magnitude, sign, Width::Bits64);
        encoder.emit(Form::Andps, Width::Bits32, sign, reg);
        encoder.emit(Form::Andnps, Width::Bits32, magnitude, reg);
        copyRegister(reg, magnitude, Width::Bits64);
    }
    encoder.emitStore(Form::FloatStore, width, memory, reg);
    encoder.emit(Form::X87StoreControl, Width::Bits16, oldControl);
    encoder.emit(Form::MovzxRegRm16, Width::Bits32, control, oldControl);
    encoder.emitImmediate(Form::AndRmImm, Width::Bits32, control, ~0xc00);
    const int modeBits = mode == Mode::Even   ? 0
                         : mode == Mode::Up   ? 0x800
                         : mode == Mode::Zero ? 0xc00
                                              : 0x400;
    encoder.emitImmediate(Form::OrRmImm, Width::Bits32, control, modeBits);
    encoder.emitStore(Form::MovRmReg, Width::Bits16, newControl, control);
    encoder.emit(isDouble ? Form::X87LoadDouble : Form::X87LoadSingle, width, memory);
    if (mode == Mode::Away)
    {
        encoder.loadConstant(control, 0x3f000000); // One half.
        encoder.emitStore(Form::MovRmReg, Width::Bits32, memory.plus(12), control);
        encoder.emit(Form::X87AddSingle, Width::Bits32, memory.plus(12));
    }
    encoder.emit(Form::X87LoadControl, Width::Bits16, newControl);
    encoder.emit(Form::X87Round);
    encoder.emit(Form::X87LoadControl, Width::Bits16, oldControl);
    encoder.emit(isDouble ? Form::X87StoreDouble : Form::X87StoreSingle, width, memory);
    encoder.emit(Form::FloatLoad, width, reg, memory);
    if (sign != Register::None)
    {
        encoder.emit(Form::Orps, Width::Bits32, reg, sign);
    }
    defineResult(instruction, reg);
}

void FastGenerator::generateFloatMinMax(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const bool isMin = opcode == Opcode::FMin || opcode == Opcode::FMinNum;
    const bool numberWins = opcode == Opcode::FMinNum || opcode == Opcode::FMaxNum;
    const Width width = floatWidth(typeOf(operands[0]));
    const Register right = use(operands[1]);
    const Register left = take(operands[0]);
    writeFloatMinMax(left, right, width, isMin, numberWins);
    defineResult(instruction, left);
}

void FastGenerator::writeFloatMinMax(Register left, Register right, Width width, bool isMin,
                                     bool numberWins)
{
    const Label done = encoder.newLabel();
    const Label isOrdered = encoder.newLabel();
    const Label isDifferent = encoder.newLabel();
    encoder.emit(Form::FloatCompare, width, left, right);
    encoder.jumpIf(Condition::NoParity, isOrdered);
    if (numberWins)
    {
        // Keeps the left operand if it is a number, and otherwise takes the right one.
        encoder.emit(Form::FloatCompare, width, left, left);
        encoder.jumpIf(Condition::NoParity, done);
        copyRegister(left, right, Width::Bits64);
        // Makes a signaling NaN quiet, and changes nothing else.
        encoder.emit(Form::FloatCompare, width, left, left);
        encoder.jumpIf(Condition::NoParity, done);
    }
    encoder.emit(Form::FloatAdd, width, left, right);
    encoder.jump(done);
    encoder.bind(isOrdered);
    encoder.jumpIf(Condition::NotEqual, isDifferent);
    // Equal numbers only differ in the sign of zero.
    encoder.emit(isMin ? Form::Orps : Form::Andps, Width::Bits32, left, right);
    encoder.jump(done);
    encoder.bind(isDifferent);
    encoder.emit(isMin ? Form::FloatMin : Form::FloatMax, width, left, right);
    encoder.bind(done);
}

FlagTest FastGenerator::compareFloats(Instruction comparison)
{
    const auto operands = function->operands(comparison);
    auto predicate = function->info(comparison).detailAs<FloatPredicate>();
    Value left = operands[0];
    Value right = operands[1];
    using enum FloatPredicate;
    // The carry flag is also set for NaN, so `less` turns into `greater` where NaN must fail.
    if (predicate == OrderedLess || predicate == OrderedLessEqual ||
        predicate == UnorderedGreater || predicate == UnorderedGreaterEqual)
    {
        std::swap(left, right);
        predicate = lil::swapOperands(predicate);
    }
    const RegisterOrMemory second = operand(right);
    encoder.emit(Form::FloatCompare, floatWidth(typeOf(left)), use(left), second);
    switch (predicate)
    {
    case OrderedEqual:
        return {.first = Condition::Equal, .second = Condition::NoParity, .needsBoth = true};
    case OrderedNotEqual:
        return {.first = Condition::NotEqual};
    case OrderedGreater:
        return {.first = Condition::Above};
    case OrderedGreaterEqual:
        return {.first = Condition::AboveEqual};
    case UnorderedEqual:
        return {.first = Condition::Equal};
    case UnorderedNotEqual:
        return {.first = Condition::NotEqual, .second = Condition::Parity};
    case UnorderedLess:
        return {.first = Condition::Below};
    case UnorderedLessEqual:
        return {.first = Condition::BelowEqual};
    case Ordered:
        return {.first = Condition::NoParity};
    case Unordered:
        return {.first = Condition::Parity};
    case OrderedLess:
    case OrderedLessEqual:
    case UnorderedGreater:
    case UnorderedGreaterEqual:
        break;
    }
    return {};
}

// Tests the encoding. Without its sign, each class is a range of numbers.
void FastGenerator::generateFloatClass(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const Encoding bits(typeOf(value));
    const Width width = floatWidth(typeOf(value));
    const std::uint64_t classes = function->info(instruction).immediate;
    const auto wants = [&](FloatClass kind)
    { return (classes & static_cast<std::uint64_t>(kind)) != 0; };
    const Register source = use(value);
    const Register whole = newGeneral();
    const Register magnitude = newGeneral();
    const Register result = newGeneral();
    const Register part = newGeneral();
    const Register limit = newGeneral();
    encoder.emitStore(Form::MovFromVector, width, whole, source);
    encoder.loadConstant(result, 0);
    encoder.loadConstant(limit, bits.sign() - 1);
    encoder.emitStore(Form::MovRmReg, width, magnitude, whole);
    encoder.emit(Form::AndRegRm, width, magnitude, limit);

    // Adds `first <= number < end` to the result.
    const auto addRange = [&](Register number, std::uint64_t first, std::uint64_t end)
    {
        encoder.loadConstant(limit, 0 - first);
        encoder.emit(Form::Lea, Width::Bits64, part, Address{.base = number, .index = limit});
        encoder.loadConstant(limit, end - first);
        encoder.emit(Form::CmpRegRm, width, part, limit);
        encoder.setIf(Condition::Below, part);
        encoder.emit(Form::OrRegRm, Width::Bits32, result, part);
    };

    struct Range
    {
        FloatClass negative;
        FloatClass positive;
        std::uint64_t first;
        std::uint64_t end;
    };
    using enum FloatClass;
    for (const Range& range :
         {Range{NegativeZero, PositiveZero, 0, 1},
          Range{NegativeSubnormal, PositiveSubnormal, 1, bits.smallestNormal()},
          Range{NegativeNormal, PositiveNormal, bits.smallestNormal(), bits.infinity()},
          Range{NegativeInfinity, PositiveInfinity, bits.infinity(), bits.infinity() + 1}})
    {
        if (wants(range.negative) && wants(range.positive))
        {
            addRange(magnitude, range.first, range.end);
        }
        else if (wants(range.positive))
        {
            addRange(whole, range.first, range.end);
        }
        else if (wants(range.negative))
        {
            addRange(whole, bits.sign() + range.first, bits.sign() + range.end);
        }
    }
    if (wants(SignalingNan))
    {
        addRange(magnitude, bits.infinity() + 1, bits.quietNan());
    }
    if (wants(QuietNan))
    {
        addRange(magnitude, bits.quietNan(), bits.sign());
    }
    defineResult(instruction, result);
}

void FastGenerator::generateIntToFloat(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const bool isSigned = function->opcode(instruction) == Opcode::IToFS;
    const Type type = typeOf(function->result(instruction));
    const Form form = type.floatKind() == FloatKind::F64 ? Form::IntToDouble : Form::IntToSingle;
    const Register number = takeExtended(value, isSigned ? Signed : Unsigned);
    const Register reg = newVector();
    // The conversion keeps the upper bits of the register. Clearing them avoids waiting for
    // whatever wrote them.
    encoder.emit(Form::Xorps, Width::Bits32, reg, reg);
    if (isSigned || widthOf(value) < 64)
    {
        encoder.emit(form, Width::Bits64, reg, number);
        defineResult(instruction, reg);
        return;
    }
    // Numbers with the top bit set are halved first. The lost bit still counts for rounding.
    const Register half = newGeneral();
    const Label isLarge = encoder.newLabel();
    const Label done = encoder.newLabel();
    encoder.emitStore(Form::TestRmReg, Width::Bits64, number, number);
    encoder.jumpIf(Condition::Negative, isLarge);
    encoder.emit(form, Width::Bits64, reg, number);
    encoder.jump(done);
    encoder.bind(isLarge);
    copyRegister(half, number, Width::Bits64);
    encoder.emitImmediate(Form::ShrImm, Width::Bits64, half, 1);
    encoder.emitImmediate(Form::AndRmImm, Width::Bits32, number, 1);
    encoder.emit(Form::OrRegRm, Width::Bits64, half, number);
    encoder.emit(form, Width::Bits64, reg, half);
    encoder.emit(Form::FloatAdd, floatWidth(type), reg, reg);
    encoder.bind(done);
    defineResult(instruction, reg);
}

void FastGenerator::generateFloatToInt(Instruction instruction)
{
    using enum Opcode;
    const Value value = function->operands(instruction)[0];
    const Opcode opcode = function->opcode(instruction);
    const bool isSigned = opcode == FToIS || opcode == FToITrapS;
    const bool traps = opcode == FToITrapS || opcode == FToITrapU;
    const bool inRange = function->info(instruction).flags.has(Flag::InRange);
    const Type type = typeOf(value);
    const Width width = floatWidth(type);
    const Encoding bits(type);
    const Form convert = width == Width::Bits64 ? Form::DoubleToInt : Form::SingleToInt;
    const unsigned intBits = widthOf(function->result(instruction));
    // The first power of two that does not fit.
    const unsigned limitExponent = isSigned ? intBits - 1 : intBits;

    const Register source = use(value);
    const Register result = newGeneral();
    const Register limit = newVector();
    const Label done = encoder.newLabel();
    const auto trapIf = [&](Condition condition)
    { generateTrapIf(condition, TrapReason::Conversion); };
    if (!inRange)
    {
        const std::uint64_t largest = isSigned ? (std::uint64_t{1} << (intBits - 1)) - 1
                                               : ~std::uint64_t{0} >> (64 - intBits);
        loadFloatBits(limit, bits.power(limitExponent), width);
        if (!traps)
        {
            encoder.loadConstant(result, largest);
        }
        encoder.emit(Form::FloatCompare, width, source, limit);
        if (traps)
        {
            trapIf(Condition::Parity);
            trapIf(Condition::AboveEqual);
        }
        else
        {
            const ShortJump isNan = encoder.jumpShortIf(Condition::Parity);
            encoder.jumpIf(Condition::AboveEqual, done);
            encoder.bind(isNan);
        }
    }
    if (isSigned)
    {
        if (!inRange)
        {
            // The number must be above the smallest integer minus one. Where that is not a
            // float, being at least the smallest integer means the same.
            const bool isExact = intBits - 1 <= bits.fractionBits;
            const std::uint64_t one =
                isExact ? std::uint64_t{1} << (bits.fractionBits - (intBits - 1)) : 0;
            loadFloatBits(limit, bits.sign() | (bits.power(intBits - 1) + one), width);
            if (!traps)
            {
                encoder.loadConstant(result, std::uint64_t{1} << (intBits - 1));
            }
            encoder.emit(Form::FloatCompare, width, source, limit);
            const Condition isBelow = isExact ? Condition::BelowEqual : Condition::Below;
            if (traps)
            {
                trapIf(isBelow);
            }
            else
            {
                const ShortJump isNan = encoder.jumpShortIf(Condition::Parity);
                encoder.jumpIf(isBelow, done);
                encoder.bind(isNan);
            }
        }
        encoder.emit(convert, Width::Bits64, result, source);
    }
    else
    {
        if (!inRange)
        {
            // Everything above -1 rounds to zero or more.
            loadFloatBits(limit, traps ? bits.power(0) | bits.sign() : 0, width);
            if (!traps)
            {
                encoder.loadConstant(result, 0);
            }
            encoder.emit(Form::FloatCompare, width, source, limit);
            if (traps)
            {
                trapIf(Condition::BelowEqual);
            }
            else
            {
                // Also taken for NaN.
                encoder.jumpIf(Condition::BelowEqual, done);
            }
        }
        if (intBits == 64)
        {
            // Numbers from 2^63 lose it before the conversion and get it back afterwards.
            const Label isSmall = encoder.newLabel();
            const Register reduced = newVector();
            const Register top = newGeneral();
            loadFloatBits(limit, bits.power(63), width);
            copyRegister(reduced, source, Width::Bits64);
            encoder.loadConstant(top, 0);
            encoder.emit(Form::FloatCompare, width, source, limit);
            encoder.jumpIf(Condition::Below, isSmall);
            encoder.emit(Form::FloatSub, width, reduced, limit);
            encoder.loadConstant(top, std::uint64_t{1} << 63);
            encoder.bind(isSmall);
            encoder.emit(convert, Width::Bits64, result, reduced);
            encoder.emit(Form::XorRegRm, Width::Bits64, result, top);
        }
        else
        {
            encoder.emit(convert, Width::Bits64, result, source);
        }
    }
    if (isSigned && !inRange && !traps)
    {
        // NaN gives zero. The conversion turned it into the smallest number.
        encoder.emit(Form::FloatCompare, width, source, source);
        const ShortJump isNumber = encoder.jumpShortIf(Condition::NoParity);
        encoder.loadConstant(result, 0);
        encoder.bind(isNumber);
    }
    encoder.bind(done);
    defineResult(instruction, result);
}

void FastGenerator::generateFloatConvert(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const Width from = floatWidth(typeOf(value));
    const Register reg = take(value);
    if (from != floatWidth(typeOf(function->result(instruction))))
    {
        encoder.emit(Form::FloatConvert, from, reg, reg);
    }
    defineResult(instruction, reg);
}

void FastGenerator::generateBitcast(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const Type type = typeOf(function->result(instruction));
    if (storageFor(type).storage == storageFor(typeOf(value)).storage)
    {
        generateCopy(instruction);
        return;
    }
    const Register from = use(value);
    const Register reg = newRegister(type);
    copyRegister(reg, from, operationWidth(widthOf(value)));
    defineResult(instruction, reg);
}

} // namespace blitz::x86
