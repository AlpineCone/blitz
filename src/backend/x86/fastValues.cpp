#include "backend/x86/fastGenerator.hpp"

#include <algorithm>
#include <limits>

// How the fast generator reads and writes values.
namespace blitz::x86
{

using lil::ValueKind;

namespace
{

Address frameAddress(std::int32_t offset)
{
    return {.base = Register::Rbp, .displacement = offset};
}

// Whether values take 16 bytes and use whole vector registers.
bool isWide(const codegen::StorageInfo& info)
{
    return info.size == 16;
}

Width slotWidth(const codegen::StorageInfo& info)
{
    return info.size <= 4 ? Width::Bits32 : Width::Bits64;
}

bool fitsImmediate(std::int64_t value)
{
    return value == static_cast<std::int32_t>(value);
}

} // namespace

void TrackedMachine::store(std::int32_t slot, Register from, const codegen::StorageInfo& info)
{
    encoder.emitStore(isWide(info)     ? Form::MovupsRmReg
                      : isVector(from) ? Form::FloatStore
                                       : Form::MovRmReg,
                      slotWidth(info), frameAddress(slot), from);
}

void TrackedMachine::load(Register to, std::int32_t slot, const codegen::StorageInfo& info)
{
    encoder.emit(isWide(info)   ? Form::MovupsRegRm
                 : isVector(to) ? Form::FloatLoad
                                : Form::MovRegRm,
                 slotWidth(info), to, frameAddress(slot));
}

void TrackedMachine::copy(Register to, Register from, const codegen::StorageInfo& info)
{
    if (isVector(to))
    {
        encoder.emit(Form::MovapsRegRm, Width::Bits32, to, from);
    }
    else
    {
        encoder.emitStore(Form::MovRmReg, slotWidth(info), to, from);
    }
}

FastGenerator::StorageInfo FastGenerator::storageFor(Type type) const
{
    if (isLongDouble(type))
    {
        return {.storage = Storage::Memory, .size = 16};
    }
    if (type.isFloat())
    {
        return {.storage = Storage::Float, .size = std::max(type.elementBits(64) / 8, 4U)};
    }
    return {.storage = Storage::General, .size = type.elementBits(64) <= 32 ? 4U : 8U};
}

unsigned FastGenerator::widthOf(Value value) const
{
    return typeOf(value).elementBits(64);
}

void FastGenerator::copyRegister(Register to, Register from, Width width)
{
    if (isVector(to) && isVector(from))
    {
        encoder.emit(Form::MovapsRegRm, Width::Bits32, to, from);
    }
    else if (isVector(to))
    {
        encoder.emit(Form::MovToVector, width, to, from);
    }
    else
    {
        encoder.emitStore(isVector(from) ? Form::MovFromVector : Form::MovRmReg, width, to, from);
    }
}

Address FastGenerator::slotAddress(Value slot)
{
    const lil::SlotData& data = function->slot(slot);
    const std::int32_t offset = slotOffsets[function->data(slot).owner];
    if (data.alignment <= 16)
    {
        return frameAddress(offset);
    }
    const Register reg = newGeneral();
    loadAddress(reg, slot);
    return {.base = reg};
}

void FastGenerator::loadAddress(Register reg, Value value)
{
    const lil::ValueData& data = function->data(value);
    if (data.kind == ValueKind::Slot)
    {
        encoder.emit(Form::Lea, Width::Bits64, reg, frameAddress(slotOffsets[data.owner]));
        if (const std::uint64_t alignment = function->slot(value).alignment; alignment > 16)
        {
            // Only the frame pointer's own alignment is known, so the slot has room to move down.
            encoder.emitImmediate(Form::AndRmImm, Width::Bits64, reg,
                                  -static_cast<std::int64_t>(alignment));
        }
        return;
    }
    Address address = Address::of(object::Symbol(data.owner));
    if (function->module().isDeclaration(lil::Symbol(data.owner)))
    {
        // Another file may define it far away, or not at all.
        address.relocation = object::RelocationKind::X86TableLoad32;
        encoder.emit(Form::MovRegRm, Width::Bits64, reg, address);
        return;
    }
    encoder.emit(Form::Lea, Width::Bits64, reg, address);
}

void FastGenerator::loadFloatBits(Register reg, std::uint64_t bits, Width width)
{
    if (bits == 0)
    {
        encoder.emit(Form::Xorps, Width::Bits32, reg, reg);
        return;
    }
    const Register temporary = newGeneral();
    encoder.loadConstant(temporary, bits);
    encoder.emit(Form::MovToVector, width, reg, temporary);
    tracker.unpin(temporary);
}

void FastGenerator::loadConstant(Register reg, Value constant)
{
    const ValueKind kind = function->data(constant).kind;
    if (kind == ValueKind::Slot || kind == ValueKind::Address)
    {
        loadAddress(reg, constant);
        return;
    }
    const std::uint64_t bits = function->constantWord(constant).value_or(0);
    if (isVector(reg))
    {
        loadFloatBits(reg, bits, floatWidth(typeOf(constant)));
        return;
    }
    encoder.loadConstant(reg, bits);
}

Register FastGenerator::use(Value value)
{
    const ValueKind kind = function->data(value).kind;
    if (kind == ValueKind::Result || kind == ValueKind::Parameter)
    {
        return tracker.load(value);
    }
    return take(value);
}

Register FastGenerator::take(Value value)
{
    const ValueKind kind = function->data(value).kind;
    if (kind == ValueKind::Result || kind == ValueKind::Parameter)
    {
        return tracker.take(value);
    }
    const Register reg = newRegister(typeOf(value));
    loadConstant(reg, value);
    return reg;
}

void FastGenerator::takeInto(Register reg, Value value)
{
    const ValueKind kind = function->data(value).kind;
    if (kind == ValueKind::Result || kind == ValueKind::Parameter)
    {
        tracker.takeInto(reg, value);
        return;
    }
    if (!tracker.isPinned(reg))
    {
        tracker.reserve(reg);
    }
    loadConstant(reg, value);
}

RegisterOrMemory FastGenerator::operand(Value value)
{
    const ValueKind kind = function->data(value).kind;
    if ((kind == ValueKind::Result || kind == ValueKind::Parameter) &&
        tracker.registerOf(value) == Register::None && tracker.isDying(value))
    {
        return frameAddress(tracker.slotOf(value));
    }
    return use(value);
}

std::optional<std::int64_t> FastGenerator::immediate(Value value, Signedness signedness)
{
    const std::optional<std::uint64_t> bits = function->constantWord(value);
    if (!bits || typeOf(value).isFloat())
    {
        return std::nullopt;
    }
    const unsigned unused = 64 - widthOf(value);
    const std::int64_t extended = signedness == Signedness::Signed
                                      ? static_cast<std::int64_t>(*bits << unused) >> unused
                                      : static_cast<std::int64_t>(*bits << unused >> unused);
    return fitsImmediate(extended) ? std::optional(extended) : std::nullopt;
}

void FastGenerator::extend(Register reg, unsigned width, Signedness signedness)
{
    const bool isSigned = signedness == Signedness::Signed;
    switch (width)
    {
    case 8:
        encoder.emit(isSigned ? Form::MovsxRegRm8 : Form::MovzxRegRm8,
                     isSigned ? Width::Bits64 : Width::Bits32, reg, reg);
        return;
    case 16:
        encoder.emit(isSigned ? Form::MovsxRegRm16 : Form::MovzxRegRm16,
                     isSigned ? Width::Bits64 : Width::Bits32, reg, reg);
        return;
    case 32:
        if (isSigned)
        {
            encoder.emit(Form::MovsxdRegRm32, Width::Bits64, reg, reg);
        }
        else
        {
            encoder.emitStore(Form::MovRmReg, Width::Bits32, reg, reg);
        }
        return;
    case 64:
        return;
    default:
        break;
    }
    if (!isSigned && width < 32)
    {
        encoder.emitImmediate(Form::AndRmImm, Width::Bits32, reg, (std::int64_t{1} << width) - 1);
        return;
    }
    encoder.emitImmediate(Form::ShlImm, Width::Bits64, reg, 64 - width);
    encoder.emitImmediate(isSigned ? Form::SarImm : Form::ShrImm, Width::Bits64, reg, 64 - width);
}

Register FastGenerator::takeExtended(Value value, Signedness signedness)
{
    const unsigned width = widthOf(value);
    if (const auto bits = function->constantWord(value); bits && !typeOf(value).isFloat())
    {
        const Register reg = newGeneral();
        takeExtendedInto(reg, value, signedness);
        return reg;
    }
    // From a slot or a register that stays in use, one instruction copies and extends.
    if ((width == 8 || width == 16 || width == 32) &&
        (!tracker.isDying(value) || tracker.registerOf(value) == Register::None))
    {
        const bool isSigned = signedness == Signedness::Signed;
        const RegisterOrMemory from = operand(value);
        const Register reg = newGeneral();
        const Form form = width == 8    ? isSigned ? Form::MovsxRegRm8 : Form::MovzxRegRm8
                          : width == 16 ? isSigned ? Form::MovsxRegRm16 : Form::MovzxRegRm16
                          : isSigned    ? Form::MovsxdRegRm32
                                        : Form::MovRegRm;
        encoder.emit(form, isSigned ? Width::Bits64 : Width::Bits32, reg, from);
        return reg;
    }
    const Register reg = take(value);
    extend(reg, width, signedness);
    return reg;
}

void FastGenerator::takeExtendedInto(Register reg, Value value, Signedness signedness)
{
    const unsigned width = widthOf(value);
    if (const auto bits = function->constantWord(value))
    {
        if (!tracker.isPinned(reg))
        {
            tracker.reserve(reg);
        }
        const unsigned unused = 64 - width;
        encoder.loadConstant(reg, signedness == Signedness::Signed
                                      ? static_cast<std::uint64_t>(
                                            static_cast<std::int64_t>(*bits << unused) >> unused)
                                      : *bits << unused >> unused);
        return;
    }
    takeInto(reg, value);
    extend(reg, width, signedness);
}

void FastGenerator::define(Value result, Register reg)
{
    tracker.define(result, reg, storageFor(typeOf(result)));
}

void FastGenerator::defineResult(Instruction instruction, Register reg, std::size_t index)
{
    define(function->results(instruction)[index], reg);
}

Address FastGenerator::addressOf(Value pointer)
{
    const lil::ValueData& data = function->data(pointer);
    if (data.kind == ValueKind::Slot)
    {
        return slotAddress(pointer);
    }
    if (data.kind == ValueKind::Address &&
        !function->module().isDeclaration(lil::Symbol(data.owner)))
    {
        return Address::of(object::Symbol(data.owner));
    }
    if (!joined.isValid() || data.kind != ValueKind::Result ||
        function->definition(pointer) != joined)
    {
        return {.base = use(pointer)};
    }

    // The pointer is the sum of a base and a scaled index.
    const auto operands = function->operands(joined);
    const std::uint64_t scale = function->info(joined).immediate;
    Address address = addressOf(operands[0]);
    if (const auto index = function->constantWord(operands[1]))
    {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(std::int64_t{address.displacement}) + *index * scale;
        if (fitsImmediate(static_cast<std::int64_t>(offset)))
        {
            address.displacement = static_cast<std::int32_t>(offset);
            return address;
        }
    }
    if (address.symbol.isValid())
    {
        const Register base = newGeneral();
        encoder.emit(Form::Lea, Width::Bits64, base, address);
        address = {.base = base};
    }
    const bool isSimple = scale == 1 || scale == 2 || scale == 4 || scale == 8;
    if (isSimple)
    {
        address.index = use(operands[1]);
        address.scaleLog2 = static_cast<std::uint8_t>(std::countr_zero(scale));
        return address;
    }
    address.index = take(operands[1]);
    if (fitsImmediate(static_cast<std::int64_t>(scale)))
    {
        encoder.emitImmediate(Form::ImulRegRmImm, Width::Bits64, address.index, address.index,
                              static_cast<std::int64_t>(scale));
    }
    else
    {
        const Register factor = newGeneral();
        encoder.loadConstant(factor, scale);
        encoder.emit(Form::ImulRegRm, Width::Bits64, address.index, factor);
        tracker.unpin(factor);
    }
    return address;
}

Address FastGenerator::scratchMemory()
{
    if (scratchSlot == 0)
    {
        scratchSlot = tracker.frame.allocate(16, 16);
    }
    return frameAddress(scratchSlot);
}

} // namespace blitz::x86
