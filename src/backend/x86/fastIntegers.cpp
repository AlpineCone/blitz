#include "backend/x86/fastGenerator.hpp"

#include <bit>
#include <utility>

// Integers, bits, comparisons and selection in the fast generator.
namespace blitz::x86
{

using lil::CombineKind;
using lil::Flag;
using lil::IntPredicate;
using lil::TrapReason;
using enum Signedness;

namespace
{

// The form that takes an immediate stands two behind the one that writes to memory.
Form immediateForm(Form registerForm)
{
    return static_cast<Form>(static_cast<unsigned>(registerForm) + 2);
}

Form loadForm(Form registerForm)
{
    return static_cast<Form>(static_cast<unsigned>(registerForm) + 1);
}

std::uint64_t lowMask(unsigned bits)
{
    return ~std::uint64_t{0} >> (64 - bits);
}

} // namespace

void FastGenerator::generateBinary(Instruction instruction, Form form, bool isCommutative)
{
    const auto operands = function->operands(instruction);
    Value left = operands[0];
    Value right = operands[1];
    const Width width = operationWidth(widthOf(left));
    if (isCommutative && (immediate(left) ||
                          (!tracker.isDying(left) && tracker.isDying(right) && !immediate(right))))
    {
        std::swap(left, right);
    }
    if (const auto value = immediate(right))
    {
        const Register reg = take(left);
        encoder.emitImmediate(immediateForm(form), width, reg, *value);
        defineResult(instruction, reg);
        return;
    }
    const RegisterOrMemory second = operand(right);
    const Register reg = take(left);
    encoder.emit(loadForm(form), width, reg, second);
    defineResult(instruction, reg);
}

void FastGenerator::generateMultiply(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    Value left = operands[0];
    Value right = operands[1];
    const Width width = operationWidth(widthOf(left));
    if (immediate(left))
    {
        std::swap(left, right);
    }
    if (const auto value = immediate(right))
    {
        const RegisterOrMemory first = operand(left);
        const Register reg = newGeneral();
        encoder.emitImmediate(Form::ImulRegRmImm, width, reg, first, *value);
        defineResult(instruction, reg);
        return;
    }
    const RegisterOrMemory second = operand(right);
    const Register reg = take(left);
    encoder.emit(Form::ImulRegRm, width, reg, second);
    defineResult(instruction, reg);
}

// Puts a shift amount into rcx, reduced modulo the width. The processor itself only looks at
// the lowest 5 bits, or 6 for 64-bit operations.
void FastGenerator::loadShiftAmount(Value amount, unsigned width)
{
    const bool inRange = function->info(currentInstruction).flags.has(Flag::InRange);
    if (width == 32 || width == 64 || inRange)
    {
        takeInto(Register::Rcx, amount);
        return;
    }
    if (std::has_single_bit(width))
    {
        takeInto(Register::Rcx, amount);
        encoder.emitImmediate(Form::AndRmImm, Width::Bits32, Register::Rcx, width - 1);
        return;
    }
    tracker.reserve(Register::Rcx);
    takeExtendedInto(Register::Rax, amount, Unsigned);
    tracker.reserve(Register::Rdx);
    encoder.emit(Form::XorRegRm, Width::Bits32, Register::Rdx, Register::Rdx);
    encoder.loadConstant(Register::Rcx, width);
    encoder.emit(Form::Div, operationWidth(width), Register::Rcx);
    encoder.emitStore(Form::MovRmReg, Width::Bits32, Register::Rcx, Register::Rdx);
    tracker.unpin(Register::Rax);
    tracker.unpin(Register::Rdx);
}

void FastGenerator::generateShift(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const unsigned width = widthOf(operands[0]);
    const Width size = operationWidth(width);
    const Form byAmount = opcode == Opcode::Shl    ? Form::ShlCl
                          : opcode == Opcode::ShrU ? Form::ShrCl
                                                   : Form::SarCl;
    const auto takeLeft = [&]
    {
        return opcode == Opcode::Shl
                   ? take(operands[0])
                   : takeExtended(operands[0], opcode == Opcode::ShrU ? Unsigned : Signed);
    };
    if (const auto amount = function->constantWord(operands[1]))
    {
        const Register reg = takeLeft();
        if (const auto reduced = static_cast<std::int64_t>(*amount % width); reduced != 0)
        {
            encoder.emitImmediate(static_cast<Form>(static_cast<unsigned>(byAmount) + 1), size, reg,
                                  reduced);
        }
        defineResult(instruction, reg);
        return;
    }
    loadShiftAmount(operands[1], width);
    const Register reg = takeLeft();
    encoder.emit(byAmount, size, reg);
    defineResult(instruction, reg);
}

void FastGenerator::generateRotate(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const bool isLeft = function->opcode(instruction) == Opcode::RotL;
    const unsigned width = widthOf(operands[0]);
    if (const auto native = nativeWidth(width))
    {
        if (const auto amount = function->constantWord(operands[1]))
        {
            const Register reg = take(operands[0]);
            encoder.emitImmediate(isLeft ? Form::RolImm : Form::RorImm, *native, reg,
                                  static_cast<std::int64_t>(*amount % width));
            defineResult(instruction, reg);
            return;
        }
        // The processor reduces the amount to 5 bits, which keeps it equal modulo 8 and 16.
        takeInto(Register::Rcx, operands[1]);
        const Register reg = take(operands[0]);
        encoder.emit(isLeft ? Form::RolCl : Form::RorCl, *native, reg);
        defineResult(instruction, reg);
        return;
    }
    // Joins two shifted copies. The amount is below the width, so both shifts are valid.
    loadShiftAmount(operands[1], width);
    const Register low = takeExtended(operands[0], Unsigned);
    const Register high = newGeneral();
    copyRegister(high, low, Width::Bits64);
    encoder.emit(isLeft ? Form::ShlCl : Form::ShrCl, Width::Bits64, high);
    encoder.emit(Form::Neg, Width::Bits32, Register::Rcx);
    encoder.emitImmediate(Form::AddRmImm, Width::Bits32, Register::Rcx, width);
    encoder.emit(isLeft ? Form::ShrCl : Form::ShlCl, Width::Bits64, low);
    encoder.emit(Form::OrRegRm, Width::Bits64, low, high);
    defineResult(instruction, low);
}

void FastGenerator::generateFunnel(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const bool isLeft = function->opcode(instruction) == Opcode::FunnelL;
    const unsigned width = widthOf(operands[0]);
    const Value high = operands[0];
    const Value low = operands[1];
    if (width == 32 || width == 64)
    {
        const Width size = operationWidth(width);
        takeInto(Register::Rcx, operands[2]);
        const Register other = use(isLeft ? low : high);
        const Register reg = take(isLeft ? high : low);
        encoder.emitStore(isLeft ? Form::ShldCl : Form::ShrdCl, size, reg, other);
        defineResult(instruction, reg);
        return;
    }
    loadShiftAmount(operands[2], width);
    const Register lowPart = takeExtended(low, Unsigned);
    const Register highPart = take(high);
    encoder.emit(isLeft ? Form::ShlCl : Form::ShrCl, Width::Bits64, isLeft ? highPart : lowPart);
    encoder.emit(Form::Neg, Width::Bits32, Register::Rcx);
    encoder.emitImmediate(Form::AddRmImm, Width::Bits32, Register::Rcx, width);
    encoder.emit(isLeft ? Form::ShrCl : Form::ShlCl, Width::Bits64, isLeft ? lowPart : highPart);
    encoder.emit(Form::OrRegRm, Width::Bits64, highPart, lowPart);
    defineResult(instruction, highPart);
}

void FastGenerator::generateTrapIf(Condition condition, TrapReason reason)
{
    const Label label = encoder.newLabel();
    trapExits.push({label, reason});
    encoder.jumpIf(condition, label);
}

void FastGenerator::generateDivision(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const bool isSigned = opcode == Opcode::DivS || opcode == Opcode::RemS;
    const bool isDivision = opcode == Opcode::DivS || opcode == Opcode::DivU;
    const bool isUnchecked = function->info(instruction).flags.has(Flag::Unchecked);
    const Signedness signedness = isSigned ? Signed : Unsigned;
    const unsigned width = widthOf(operands[0]);
    const Width size = operationWidth(width);

    const auto divisorBits = function->constantWord(operands[1]);
    const auto isKnownNot = [&](std::uint64_t value)
    { return divisorBits.has_value() && (*divisorBits & lowMask(width)) != value; };
    takeExtendedInto(Register::Rax, operands[0], signedness);
    tracker.reserve(Register::Rdx);
    const Register divisor = takeExtended(operands[1], signedness);
    if (!isUnchecked && !isKnownNot(0))
    {
        encoder.emitStore(Form::TestRmReg, size, divisor, divisor);
        generateTrapIf(Condition::Equal, TrapReason::DivideByZero);
    }
    std::optional<ShortJump> skip;
    if (isSigned && !isKnownNot(lowMask(width)) && !(isUnchecked && isDivision))
    {
        encoder.emitImmediate(Form::CmpRmImm, size, divisor, -1);
        const ShortJump isOrdinary = encoder.jumpShortIf(Condition::NotEqual);
        if (isDivision)
        {
            // Dividing by -1 overflows for the smallest number. Its negative is itself.
            const Register negative = Register::Rdx;
            copyRegister(negative, Register::Rax, Width::Bits64);
            if (width < 64)
            {
                encoder.emitImmediate(Form::ShlImm, Width::Bits64, negative, 64 - width);
            }
            encoder.emit(Form::Neg, Width::Bits64, negative);
            generateTrapIf(Condition::Overflow, TrapReason::Overflow);
        }
        else
        {
            encoder.emit(Form::XorRegRm, Width::Bits32, Register::Rdx, Register::Rdx);
            skip = encoder.jumpShort();
        }
        encoder.bind(isOrdinary);
    }
    if (isSigned)
    {
        encoder.emit(Form::SignExtendRax, size);
        encoder.emit(Form::Idiv, size, divisor);
    }
    else
    {
        encoder.emit(Form::XorRegRm, Width::Bits32, Register::Rdx, Register::Rdx);
        encoder.emit(Form::Div, size, divisor);
    }
    if (skip)
    {
        encoder.bind(*skip);
    }
    defineResult(instruction, isDivision ? Register::Rax : Register::Rdx);
}

// Additions, subtractions and multiplications that react to an overflow. The operands move to
// the top of the register, where the processor flags are right for every width.
void FastGenerator::generateOverflow(Instruction instruction)
{
    using enum Opcode;
    enum class Reaction : std::uint8_t
    {
        Trap,
        Saturate,
        Report
    };
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const auto isOneOf = [&](std::initializer_list<Opcode> list)
    { return std::ranges::find(list, opcode) != list.end(); };
    const Reaction reaction =
        isOneOf({AddTrapS, AddTrapU, SubTrapS, SubTrapU, MulTrapS, MulTrapU}) ? Reaction::Trap
        : isOneOf({AddSatS, AddSatU, SubSatS, SubSatU, MulSatS, MulSatU})     ? Reaction::Saturate
                                                                              : Reaction::Report;
    const bool isSigned = isOneOf({AddTrapS, SubTrapS, MulTrapS, AddSatS, SubSatS, MulSatS,
                                   AddOverflowS, SubOverflowS, MulOverflowS});
    const bool isMultiply =
        isOneOf({MulTrapS, MulTrapU, MulSatS, MulSatU, MulOverflowS, MulOverflowU});
    const bool isAdd = isOneOf({AddTrapS, AddTrapU, AddSatS, AddSatU, AddOverflowS, AddOverflowU});

    const unsigned width = widthOf(operands[0]);
    const Width size = operationWidth(width);
    const unsigned shift = width == 32 || width == 64 ? 0 : bitCount(size) - width;
    const bool usesRax = isMultiply && !isSigned;
    if (usesRax)
    {
        takeInto(Register::Rax, operands[0]);
        tracker.reserve(Register::Rdx);
    }
    const Register right = isMultiply && shift != 0
                               ? takeExtended(operands[1], isSigned ? Signed : Unsigned)
                               : take(operands[1]);
    const Register left = usesRax ? Register::Rax : take(operands[0]);
    if (shift != 0)
    {
        encoder.emitImmediate(Form::ShlImm, size, left, shift);
        if (!isMultiply)
        {
            encoder.emitImmediate(Form::ShlImm, size, right, shift);
        }
    }

    Register limit = Register::None;
    if (reaction == Reaction::Saturate)
    {
        // The limit on the side where the exact result lies.
        limit = newGeneral();
        const unsigned bits = bitCount(size);
        if (isSigned)
        {
            const Register largest = newGeneral();
            copyRegister(limit, left, size);
            if (isMultiply)
            {
                encoder.emit(Form::XorRegRm, size, limit, right);
            }
            encoder.emitImmediate(Form::SarImm, size, limit, bits - 1);
            encoder.loadConstant(largest, lowMask(bits - 1));
            encoder.emit(Form::XorRegRm, size, limit, largest);
            tracker.unpin(largest);
        }
        else
        {
            encoder.loadConstant(limit, isAdd || isMultiply ? lowMask(bits) : 0);
        }
    }

    if (usesRax)
    {
        encoder.emit(Form::Mul, size, right);
    }
    else
    {
        encoder.emit(isMultiply ? Form::ImulRegRm
                     : isAdd    ? Form::AddRegRm
                                : Form::SubRegRm,
                     size, left, right);
    }
    const Condition overflow = isSigned || isMultiply ? Condition::Overflow : Condition::Below;
    if (reaction == Reaction::Trap)
    {
        generateTrapIf(overflow, TrapReason::Overflow);
    }
    else if (reaction == Reaction::Saturate)
    {
        encoder.moveIf(overflow, size, left, limit);
    }
    else
    {
        encoder.setIf(overflow, right);
    }
    if (shift != 0)
    {
        encoder.emitImmediate(Form::ShrImm, size, left, shift);
    }
    defineResult(instruction, left);
    if (reaction == Reaction::Report)
    {
        defineResult(instruction, right, 1);
    }
}

void FastGenerator::generateCarry(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const bool isAdd = function->opcode(instruction) == Opcode::AddCarry;
    const unsigned width = widthOf(operands[0]);
    if (width == 64)
    {
        const RegisterOrMemory right = operand(operands[1]);
        const Register carry = take(operands[2]);
        const Register left = take(operands[0]);
        encoder.emitImmediate(Form::BtRmImm, Width::Bits32, carry, 0);
        encoder.emit(isAdd ? Form::AdcRegRm : Form::SbbRegRm, Width::Bits64, left, right);
        encoder.setIf(Condition::Below, carry);
        defineResult(instruction, left);
        defineResult(instruction, carry, 1);
        return;
    }
    // The bit above the width is the carry or borrow.
    const Register right = takeExtended(operands[1], Unsigned);
    const Register extra = takeExtended(operands[2], Unsigned);
    const Register left = takeExtended(operands[0], Unsigned);
    const Form form = isAdd ? Form::AddRegRm : Form::SubRegRm;
    encoder.emit(form, Width::Bits64, left, right);
    encoder.emit(form, Width::Bits64, left, extra);
    copyRegister(extra, left, Width::Bits64);
    encoder.emitImmediate(Form::ShrImm, Width::Bits64, extra, width);
    defineResult(instruction, left);
    defineResult(instruction, extra, 1);
}

void FastGenerator::generateWideMultiply(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const bool isSigned = function->opcode(instruction) == Opcode::MulWideS;
    const Signedness signedness = isSigned ? Signed : Unsigned;
    const unsigned width = widthOf(operands[0]);
    if (width <= 32)
    {
        const Register right = takeExtended(operands[1], signedness);
        const Register low = takeExtended(operands[0], signedness);
        encoder.emit(Form::ImulRegRm, Width::Bits64, low, right);
        copyRegister(right, low, Width::Bits64);
        encoder.emitImmediate(Form::ShrImm, Width::Bits64, right, width);
        defineResult(instruction, low);
        defineResult(instruction, right, 1);
        return;
    }
    takeExtendedInto(Register::Rax, operands[0], signedness);
    tracker.reserve(Register::Rdx);
    const Register right = takeExtended(operands[1], signedness);
    encoder.emit(isSigned ? Form::Imul : Form::Mul, Width::Bits64, right);
    if (width < 64)
    {
        encoder.emitImmediate(Form::ShldImm, Width::Bits64, Register::Rax, Register::Rdx,
                              64 - width);
    }
    defineResult(instruction, Register::Rax);
    defineResult(instruction, Register::Rdx, 1);
}

void FastGenerator::generateAbs(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const Width size = operationWidth(widthOf(value));
    const Register reg = takeExtended(value, Signed);
    const Register sign = newGeneral();
    copyRegister(sign, reg, size);
    encoder.emitImmediate(Form::SarImm, size, sign, bitCount(size) - 1);
    encoder.emit(Form::XorRegRm, size, reg, sign);
    encoder.emit(Form::SubRegRm, size, reg, sign);
    defineResult(instruction, reg);
}

void FastGenerator::generateMinMax(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Opcode opcode = function->opcode(instruction);
    const bool isSigned = opcode == Opcode::MinS || opcode == Opcode::MaxS;
    const bool isMin = opcode == Opcode::MinS || opcode == Opcode::MinU;
    const Width size = operationWidth(widthOf(operands[0]));
    const Signedness signedness = isSigned ? Signed : Unsigned;
    const Register right = takeExtended(operands[1], signedness);
    const Register left = takeExtended(operands[0], signedness);
    encoder.emit(Form::CmpRegRm, size, left, right);
    const Condition replace = isSigned ? isMin ? Condition::Greater : Condition::Less
                              : isMin  ? Condition::Above
                                       : Condition::Below;
    encoder.moveIf(replace, size, left, right);
    defineResult(instruction, left);
}

void FastGenerator::generateCount(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const bool isLeading = function->opcode(instruction) == Opcode::Clz;
    const unsigned width = widthOf(value);
    const Register reg = take(value);
    if (isLeading)
    {
        if (width < 64)
        {
            // Shifting in a one below the number gives zero the right result too.
            encoder.emitImmediate(Form::ShlImm, Width::Bits64, reg, 64 - width);
            encoder.emitImmediate(Form::BtsRmImm, Width::Bits64, reg, 63 - width);
        }
        if (features.has(CpuFeature::Lzcnt))
        {
            encoder.emit(Form::Lzcnt, Width::Bits64, reg, reg);
            defineResult(instruction, reg);
            return;
        }
        const Register position = newGeneral();
        encoder.emit(Form::Bsr, Width::Bits64, position, reg);
        if (width == 64)
        {
            encoder.loadConstant(reg, 127);
            encoder.moveIf(Condition::Equal, Width::Bits64, position, reg);
        }
        encoder.emitImmediate(Form::XorRmImm, Width::Bits32, position, 63);
        defineResult(instruction, position);
        return;
    }
    if (width < 64)
    {
        encoder.emitImmediate(Form::BtsRmImm, Width::Bits64, reg, width);
    }
    if (features.has(CpuFeature::Bmi1))
    {
        encoder.emit(Form::Tzcnt, Width::Bits64, reg, reg);
        defineResult(instruction, reg);
        return;
    }
    const Register position = newGeneral();
    encoder.emit(Form::Bsf, Width::Bits64, position, reg);
    if (width == 64)
    {
        encoder.loadConstant(reg, 64);
        encoder.moveIf(Condition::Equal, Width::Bits64, position, reg);
    }
    defineResult(instruction, position);
}

void FastGenerator::generatePopCount(Instruction instruction)
{
    const Register reg = takeExtended(function->operands(instruction)[0], Unsigned);
    if (features.has(CpuFeature::Popcnt))
    {
        encoder.emit(Form::Popcnt, Width::Bits64, reg, reg);
        defineResult(instruction, reg);
        return;
    }
    // Adds neighboring bits, then pairs, then groups of four. The multiplication adds the bytes.
    const Register mask = newGeneral();
    const Register part = newGeneral();
    const auto shiftAndMask = [&](int distance, std::uint64_t bits)
    {
        copyRegister(part, reg, Width::Bits64);
        encoder.emitImmediate(Form::ShrImm, Width::Bits64, part, distance);
        encoder.loadConstant(mask, bits);
        encoder.emit(Form::AndRegRm, Width::Bits64, part, mask);
    };
    shiftAndMask(1, 0x5555555555555555);
    encoder.emit(Form::SubRegRm, Width::Bits64, reg, part);
    shiftAndMask(2, 0x3333333333333333);
    encoder.emit(Form::AndRegRm, Width::Bits64, reg, mask);
    encoder.emit(Form::AddRegRm, Width::Bits64, reg, part);
    copyRegister(part, reg, Width::Bits64);
    encoder.emitImmediate(Form::ShrImm, Width::Bits64, part, 4);
    encoder.emit(Form::AddRegRm, Width::Bits64, reg, part);
    encoder.loadConstant(mask, 0x0f0f0f0f0f0f0f0f);
    encoder.emit(Form::AndRegRm, Width::Bits64, reg, mask);
    encoder.loadConstant(mask, 0x0101010101010101);
    encoder.emit(Form::ImulRegRm, Width::Bits64, reg, mask);
    encoder.emitImmediate(Form::ShrImm, Width::Bits64, reg, 56);
    defineResult(instruction, reg);
}

void FastGenerator::generateByteSwap(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const unsigned width = widthOf(value);
    const Width size = operationWidth(width);
    const Register reg = take(value);
    encoder.emit(Form::Bswap, size, reg);
    if (const unsigned shift = bitCount(size) - width; shift != 0)
    {
        encoder.emitImmediate(Form::ShrImm, size, reg, shift);
    }
    defineResult(instruction, reg);
}

void FastGenerator::generateBitReverse(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const unsigned width = widthOf(value);
    const Register reg = take(value);
    const Register mask = newGeneral();
    const Register part = newGeneral();
    encoder.emit(Form::Bswap, Width::Bits64, reg);

    // Swaps the halves of every byte, then the pairs, then the single bits.
    struct Step
    {
        int distance;
        std::uint64_t mask;
    };

    for (const Step step :
         {Step{4, 0x0f0f0f0f0f0f0f0f}, Step{2, 0x3333333333333333}, Step{1, 0x5555555555555555}})
    {
        encoder.loadConstant(mask, step.mask);
        copyRegister(part, reg, Width::Bits64);
        encoder.emitImmediate(Form::ShrImm, Width::Bits64, part, step.distance);
        encoder.emit(Form::AndRegRm, Width::Bits64, part, mask);
        encoder.emit(Form::AndRegRm, Width::Bits64, reg, mask);
        encoder.emitImmediate(Form::ShlImm, Width::Bits64, reg, step.distance);
        encoder.emit(Form::OrRegRm, Width::Bits64, reg, part);
    }
    if (width < 64)
    {
        encoder.emitImmediate(Form::ShrImm, Width::Bits64, reg, 64 - width);
    }
    defineResult(instruction, reg);
}

void FastGenerator::generateExtension(Instruction instruction)
{
    const Value value = function->operands(instruction)[0];
    const bool isSigned = function->opcode(instruction) == Opcode::SExt;
    defineResult(instruction, takeExtended(value, isSigned ? Signed : Unsigned));
}

// The bits stay the same: truncation, `freeze` and pointer conversions.
void FastGenerator::generateCopy(Instruction instruction)
{
    defineResult(instruction, take(function->operands(instruction)[0]));
}

FlagTest FastGenerator::compareInts(Instruction comparison)
{
    const auto operands = function->operands(comparison);
    auto predicate = function->info(comparison).detailAs<IntPredicate>();
    Value left = operands[0];
    Value right = operands[1];
    if (immediate(left) && !immediate(right))
    {
        std::swap(left, right);
        predicate = lil::swapOperands(predicate);
    }
    const bool isSigned =
        predicate >= IntPredicate::LessS && predicate <= IntPredicate::GreaterEqualS;
    const unsigned width = widthOf(left);
    if (const auto native = nativeWidth(width))
    {
        const auto value = immediate(right);
        if (value == 0 && *native != Width::Bits8)
        {
            const Register reg = use(left);
            encoder.emitStore(Form::TestRmReg, *native, reg, reg);
        }
        else if (value)
        {
            encoder.emitImmediate(Form::CmpRmImm, *native, operand(left), *value);
        }
        else
        {
            const RegisterOrMemory second = operand(right);
            encoder.emit(Form::CmpRegRm, *native, use(left), second);
        }
    }
    else
    {
        const Signedness signedness = isSigned ? Signed : Unsigned;
        const Register first = takeExtended(left, signedness);
        if (const auto value = immediate(right, signedness))
        {
            encoder.emitImmediate(Form::CmpRmImm, Width::Bits64, first, *value);
        }
        else
        {
            encoder.emit(Form::CmpRegRm, Width::Bits64, first, takeExtended(right, signedness));
        }
    }
    using enum IntPredicate;
    switch (predicate)
    {
    case Equal:
        return {.first = Condition::Equal};
    case NotEqual:
        return {.first = Condition::NotEqual};
    case LessS:
        return {.first = Condition::Less};
    case LessEqualS:
        return {.first = Condition::LessEqual};
    case GreaterS:
        return {.first = Condition::Greater};
    case GreaterEqualS:
        return {.first = Condition::GreaterEqual};
    case LessU:
        return {.first = Condition::Below};
    case LessEqualU:
        return {.first = Condition::BelowEqual};
    case GreaterU:
        return {.first = Condition::Above};
    case GreaterEqualU:
        return {.first = Condition::AboveEqual};
    }
    return {};
}

FlagTest FastGenerator::compare(Instruction comparison)
{
    return function->opcode(comparison) == Opcode::Compare ? compareInts(comparison)
                                                           : compareFloats(comparison);
}

FlagTest FastGenerator::testCondition(Value condition)
{
    if (joined.isValid() && function->data(condition).kind == lil::ValueKind::Result &&
        function->definition(condition) == joined)
    {
        return compare(joined);
    }
    encoder.emitImmediate(Form::TestRmImm, Width::Bits8, use(condition), 1);
    return {.first = Condition::NotEqual};
}

void FastGenerator::setFromFlags(Register reg, const FlagTest& test)
{
    encoder.setIf(test.first, reg);
    if (test.second)
    {
        const Register other = newGeneral();
        encoder.setIf(*test.second, other);
        encoder.emit(test.needsBoth ? Form::AndRegRm : Form::OrRegRm, Width::Bits32, reg, other);
        tracker.unpin(other);
    }
}

void FastGenerator::jumpIf(const FlagTest& test, Label label)
{
    if (test.second && test.needsBoth)
    {
        const ShortJump skip = encoder.jumpShortIf(negate(test.first));
        encoder.jumpIf(*test.second, label);
        encoder.bind(skip);
        return;
    }
    encoder.jumpIf(test.first, label);
    if (test.second)
    {
        encoder.jumpIf(*test.second, label);
    }
}

void FastGenerator::generateSelect(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Type type = typeOf(operands[1]);
    // Everything is in registers before the comparison, because loading constants and other
    // operands must not come between it and the use of the flags.
    if (storageFor(type).storage == Storage::General)
    {
        const Width size = operationWidth(widthOf(operands[1]));
        const Register yes = use(operands[1]);
        const Register no = take(operands[2]);
        const FlagTest test = testCondition(operands[0]);
        if (test.second && test.needsBoth)
        {
            // Both conditions must hold, so either opposite chooses the second operand. The
            // result is built from the first one.
            const Register result = newGeneral();
            copyRegister(result, yes, size);
            encoder.moveIf(negate(test.first), size, result, no);
            encoder.moveIf(negate(*test.second), size, result, no);
            defineResult(instruction, result);
            return;
        }
        encoder.moveIf(test.first, size, no, yes);
        if (test.second)
        {
            encoder.moveIf(*test.second, size, no, yes);
        }
        defineResult(instruction, no);
        return;
    }
    const Register no = use(operands[2]);
    const Register result = take(operands[1]);
    const FlagTest test = testCondition(operands[0]);
    const Label done = encoder.newLabel();
    jumpIf(test, done);
    copyRegister(result, no, Width::Bits64);
    encoder.bind(done);
    defineResult(instruction, result);
}

} // namespace blitz::x86
