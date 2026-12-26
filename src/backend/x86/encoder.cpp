#include "backend/x86/encoder.hpp"

#include <limits>

namespace blitz::x86
{
namespace
{

// The longest instruction the processor accepts has 15 bytes.
constexpr std::size_t LongestInstruction = 16;

bool fitsByte(std::int64_t value)
{
    return value == static_cast<std::int8_t>(value);
}

std::uint8_t* writeNumber(std::uint8_t* out, std::uint64_t value, unsigned size)
{
    for (unsigned index = 0; index < size; ++index)
    {
        *out++ = static_cast<std::uint8_t>(value >> (8 * index));
    }
    return out;
}

unsigned immediateSize(ImmediateKind kind, Width width, std::int64_t value)
{
    switch (kind)
    {
    case ImmediateKind::None:
        return 0;
    case ImmediateKind::Byte:
        return 1;
    case ImmediateKind::Shortest:
        if (fitsByte(value))
        {
            return 1;
        }
        break;
    case ImmediateKind::Full:
        break;
    case ImmediateKind::Eight:
        return 8;
    }
    return width == Width::Bits8 ? 1 : width == Width::Bits16 ? 2 : 4;
}

} // namespace

// Writes the prefixes and the opcode.
std::uint8_t* Encoder::writeStart(std::uint8_t* out, const FormInfo& info, Width width,
                                  unsigned reg, const RegisterOrMemory& rm, std::uint8_t opcode,
                                  bool needsRex)
{
    const bool isScaled = info.widthRule == WidthRule::Any || info.widthRule == WidthRule::Wide;
    if (isScaled && width == Width::Bits16)
    {
        *out++ = 0x66;
    }
    const bool isDouble = width == Width::Bits64;
    switch (info.prefix)
    {
    case Prefix::None:
        break;
    case Prefix::P66:
        *out++ = 0x66;
        break;
    case Prefix::PF3:
        *out++ = 0xf3;
        break;
    case Prefix::PF2:
        *out++ = 0xf2;
        break;
    case Prefix::FloatScalar:
        *out++ = isDouble ? 0xf2 : 0xf3;
        break;
    case Prefix::FloatPacked:
        if (isDouble)
        {
            *out++ = 0x66;
        }
        break;
    }
    unsigned rex = reg >> 3 << 2;
    if (rm.isRegister())
    {
        rex |= encoding(rm.direct) >> 3;
    }
    else
    {
        rex |= rm.address.base != Register::None ? encoding(rm.address.base) >> 3 : 0;
        rex |= rm.address.index != Register::None ? encoding(rm.address.index) >> 3 << 1 : 0;
    }
    if ((isScaled || info.widthRule == WidthRule::RexW) && isDouble)
    {
        rex |= 8;
    }
    if (rex != 0 || needsRex)
    {
        *out++ = static_cast<std::uint8_t>(0x40 | rex);
    }
    if (info.map != OpcodeMap::One)
    {
        *out++ = 0x0f;
        if (info.map != OpcodeMap::M0F)
        {
            *out++ = info.map == OpcodeMap::M0F38 ? 0x38 : 0x3a;
        }
    }
    *out++ = opcode;
    return out;
}

// Writes the bytes that name a register or an address. `immediateSize` counts the bytes that
// follow, because addresses of symbols are relative to the end of the instruction.
std::uint8_t* Encoder::writeRm(std::uint8_t* out, unsigned reg, const RegisterOrMemory& rm,
                               unsigned immediateSize)
{
    const auto writeMode = [&](unsigned mode, unsigned low)
    { *out++ = static_cast<std::uint8_t>(mode << 6 | (reg & 7) << 3 | (low & 7)); };
    if (rm.isRegister())
    {
        writeMode(3, encoding(rm.direct));
        return out;
    }
    const Address& address = rm.address;
    const auto displacement = static_cast<std::uint32_t>(address.displacement);
    if (address.symbol.isValid())
    {
        writeMode(0, 5);
        const std::size_t offset =
            code.size() + static_cast<std::size_t>(out - code.start(LongestInstruction));
        code.addRelocation({.offset = offset,
                            .addend = std::int64_t{address.displacement} - 4 - immediateSize,
                            .symbol = address.symbol,
                            .kind = address.relocation});
        return writeNumber(out, 0, 4);
    }
    const bool hasIndex = address.index != Register::None;
    check(address.index != Register::Rsp, "rsp cannot be an index");
    const auto writeScaled = [&](unsigned base)
    {
        const unsigned index = hasIndex ? encoding(address.index) : 4;
        *out++ = static_cast<std::uint8_t>(unsigned{address.scaleLog2} << 6 | (index & 7) << 3 |
                                           (base & 7));
    };
    if (address.base == Register::None)
    {
        writeMode(0, 4);
        writeScaled(5);
        return writeNumber(out, displacement, 4);
    }
    const unsigned base = encoding(address.base);
    // The numbers of rbp and r13 without a displacement mean something else.
    const unsigned mode = displacement == 0 && (base & 7) != 5 ? 0
                          : fitsByte(address.displacement)     ? 1
                                                               : 2;
    if (hasIndex || (base & 7) == 4)
    {
        writeMode(mode, 4);
        writeScaled(base);
    }
    else
    {
        writeMode(mode, base);
    }
    return mode == 0 ? out : writeNumber(out, displacement, mode == 1 ? 1 : 4);
}

void Encoder::write(Form form, Width width, unsigned reg, const RegisterOrMemory& rm,
                    std::int64_t value, std::uint8_t opcodeOffset)
{
    const FormInfo& info = formInfo(form);
    const unsigned valueSize = immediateSize(info.immediate, width, value);
    auto opcode = static_cast<std::uint8_t>(info.opcode + opcodeOffset);
    if (info.widthRule == WidthRule::Any && width != Width::Bits8)
    {
        ++opcode;
    }
    if (info.immediate == ImmediateKind::Shortest && width != Width::Bits8 && valueSize == 1)
    {
        opcode += 2;
    }
    if (form == Form::FloatRound && width == Width::Bits64)
    {
        ++opcode;
    }
    // Without a prefix, the numbers 4 to 7 mean ah, ch, dh and bh.
    const auto isLowByte = [](Register number)
    { return number >= Register::Rsp && number <= Register::Rdi; };
    const bool isByte = info.widthRule == WidthRule::Any && width == Width::Bits8;
    const bool usesReg = info.pattern == Pattern::RmReg || info.pattern == Pattern::RegRm;
    const bool needsRex =
        ((isByte || info.rmWidth == 8) && rm.isRegister() && isLowByte(rm.direct)) ||
        (isByte && usesReg && isLowByte(static_cast<Register>(reg)));
    std::uint8_t* out = code.start(LongestInstruction);
    out = writeStart(out, info, width, reg, rm, opcode, needsRex);
    out = writeRm(out, reg, rm, valueSize);
    code.finish(writeNumber(out, static_cast<std::uint64_t>(value), valueSize));
}

void Encoder::emit(Form form, Width width)
{
    const FormInfo& info = formInfo(form);
    check(info.pattern == Pattern::None, "this instruction has operands");
    std::uint8_t* out = code.start(LongestInstruction);
    out = writeStart(out, info, width, 0, Register::Rax, info.opcode, false);
    if (info.lastByte != 0)
    {
        *out++ = info.lastByte;
    }
    code.finish(out);
}

void Encoder::emit(Form form, Width width, const RegisterOrMemory& rm)
{
    const FormInfo& info = formInfo(form);
    if (info.pattern == Pattern::Reg)
    {
        std::uint8_t* out = code.start(LongestInstruction);
        const auto opcode = static_cast<std::uint8_t>(info.opcode | (encoding(rm.direct) & 7));
        code.finish(writeStart(out, info, width, 0, rm, opcode, false));
        return;
    }
    check(info.pattern == Pattern::Rm, "this instruction has other operands");
    write(form, width, info.digit, rm, 0);
}

void Encoder::emit(Form form, Width width, Register reg, const RegisterOrMemory& rm)
{
    check(formInfo(form).pattern == Pattern::RegRm, "this instruction has other operands");
    write(form, width, encoding(reg), rm, 0);
}

void Encoder::emitStore(Form form, Width width, const RegisterOrMemory& rm, Register reg)
{
    check(formInfo(form).pattern == Pattern::RmReg, "this instruction has other operands");
    write(form, width, encoding(reg), rm, 0);
}

void Encoder::emitImmediate(Form form, Width width, const RegisterOrMemory& rm, std::int64_t value)
{
    const FormInfo& info = formInfo(form);
    check(info.pattern == Pattern::RmImm, "this instruction has other operands");
    write(form, width, info.digit, rm, value);
}

void Encoder::emitImmediate(Form form, Width width, Register reg, const RegisterOrMemory& rm,
                            std::int64_t value)
{
    const Pattern pattern = formInfo(form).pattern;
    check(pattern == Pattern::RegRmImm || pattern == Pattern::RmRegImm,
          "this instruction has other operands");
    write(form, width, encoding(reg), rm, value);
}

void Encoder::emitLocked(Form form, Width width, const RegisterOrMemory& rm, Register reg)
{
    std::uint8_t* out = code.start(1);
    *out = 0xf0;
    code.finish(out + 1);
    emitStore(form, width, rm, reg);
}

void Encoder::emitLocked(Form form, Width width, const RegisterOrMemory& rm)
{
    std::uint8_t* out = code.start(1);
    *out = 0xf0;
    code.finish(out + 1);
    emit(form, width, rm);
}

void Encoder::multiplyAdd(Width width, Register target, Register left,
                          const RegisterOrMemory& right)
{
    const FormInfo& info = formInfo(Form::FloatMulAdd);
    const unsigned reg = encoding(target);
    unsigned baseHigh = 0;
    unsigned indexHigh = 0;
    if (right.isRegister())
    {
        baseHigh = encoding(right.direct) >> 3;
    }
    else
    {
        baseHigh = right.address.base != Register::None ? encoding(right.address.base) >> 3 : 0;
        indexHigh = right.address.index != Register::None ? encoding(right.address.index) >> 3 : 0;
    }
    std::uint8_t* out = code.start(LongestInstruction);
    // The VEX prefix holds these bits inverted.
    *out++ = 0xc4;
    *out++ = static_cast<std::uint8_t>((reg >> 3 ^ 1) << 7 | (indexHigh ^ 1) << 6 |
                                       (baseHigh ^ 1) << 5 | 2);
    *out++ = static_cast<std::uint8_t>((width == Width::Bits64 ? 0x80 : 0) |
                                       (encoding(left) ^ 15) << 3 | 1);
    *out++ = info.opcode;
    code.finish(writeRm(out, reg, right, 0));
}

void Encoder::moveIf(Condition condition, Width width, Register reg, const RegisterOrMemory& rm)
{
    write(Form::Cmovcc, width, encoding(reg), rm, 0, static_cast<std::uint8_t>(condition));
}

void Encoder::setIf(Condition condition, const RegisterOrMemory& rm)
{
    write(Form::Setcc, Width::Bits32, 0, rm, 0, static_cast<std::uint8_t>(condition));
}

void Encoder::loadConstant(Register reg, std::uint64_t value)
{
    if (value > std::numeric_limits<std::uint32_t>::max() &&
        value >= static_cast<std::uint64_t>(std::int64_t{std::numeric_limits<std::int32_t>::min()}))
    {
        emitImmediate(Form::MovRmImm, Width::Bits64, reg, static_cast<std::int64_t>(value));
        return;
    }
    const bool isLong = value > std::numeric_limits<std::uint32_t>::max();
    const FormInfo& info = formInfo(isLong ? Form::MovRegImm64 : Form::MovRegImm);
    std::uint8_t* out = code.start(LongestInstruction);
    out = writeStart(out, info, isLong ? Width::Bits64 : Width::Bits32, 0, reg,
                     static_cast<std::uint8_t>(info.opcode | (encoding(reg) & 7)), false);
    code.finish(writeNumber(out, value, isLong ? 8 : 4));
}

Label Encoder::newLabel()
{
    labels.push({});
    return Label(labels.size() - 1);
}

void Encoder::bind(Label label)
{
    LabelData& data = labels[label.index()];
    check(data.place == unplaced, "the label already has a place");
    data.place = static_cast<std::uint32_t>(code.size());
    for (std::uint32_t jump = data.lastJump; jump != unplaced;)
    {
        const std::uint32_t before = code.read32(jump);
        code.write32(jump, data.place - (jump + 4));
        jump = before;
    }
}

// Writes the last four bytes of a jump.
void Encoder::writeDistance(Label label)
{
    LabelData& data = labels[label.index()];
    const auto position = static_cast<std::uint32_t>(code.size());
    const bool isPlaced = data.place != unplaced;
    std::uint8_t* out = code.start(4);
    code.finish(writeNumber(out, isPlaced ? data.place - (position + 4) : data.lastJump, 4));
    if (!isPlaced)
    {
        data.lastJump = position;
    }
}

void Encoder::jump(Label label)
{
    const std::uint32_t place = labels[label.index()].place;
    std::uint8_t* out = code.start(LongestInstruction);
    if (place != unplaced)
    {
        const std::int64_t distance =
            std::int64_t{place} - (static_cast<std::int64_t>(code.size()) + 2);
        if (fitsByte(distance))
        {
            *out++ = 0xeb;
            *out++ = static_cast<std::uint8_t>(distance);
            code.finish(out);
            return;
        }
    }
    *out++ = 0xe9;
    code.finish(out);
    writeDistance(label);
}

void Encoder::jumpIf(Condition condition, Label label)
{
    const std::uint32_t place = labels[label.index()].place;
    std::uint8_t* out = code.start(LongestInstruction);
    if (place != unplaced)
    {
        const std::int64_t distance =
            std::int64_t{place} - (static_cast<std::int64_t>(code.size()) + 2);
        if (fitsByte(distance))
        {
            *out++ = static_cast<std::uint8_t>(0x70 | static_cast<unsigned>(condition));
            *out++ = static_cast<std::uint8_t>(distance);
            code.finish(out);
            return;
        }
    }
    *out++ = 0x0f;
    *out++ = static_cast<std::uint8_t>(0x80 | static_cast<unsigned>(condition));
    code.finish(out);
    writeDistance(label);
}

void Encoder::loadLabelAddress(Register reg, Label label)
{
    // Like an address relative to a symbol, but the distance is known in the end.
    const unsigned number = encoding(reg);
    std::uint8_t* out = code.start(LongestInstruction);
    *out++ = static_cast<std::uint8_t>(0x48 | number >> 3 << 2);
    *out++ = formInfo(Form::Lea).opcode;
    *out++ = static_cast<std::uint8_t>((number & 7) << 3 | 5);
    code.finish(out);
    writeDistance(label);
}

void Encoder::writeTableEntry(Label from, Label to)
{
    code.finish(writeNumber(code.start(4), position(to) - position(from), 4));
}

ShortJump Encoder::jumpShort()
{
    std::uint8_t* out = code.start(2);
    *out++ = 0xeb;
    *out++ = 0;
    code.finish(out);
    return {static_cast<std::uint32_t>(code.size())};
}

ShortJump Encoder::jumpShortIf(Condition condition)
{
    std::uint8_t* out = code.start(2);
    *out++ = static_cast<std::uint8_t>(0x70 | static_cast<unsigned>(condition));
    *out++ = 0;
    code.finish(out);
    return {static_cast<std::uint32_t>(code.size())};
}

void Encoder::bind(ShortJump jump)
{
    const std::size_t distance = code.size() - jump.position;
    check(distance <= 127, "a short jump cannot reach this far");
    code.write8(std::size_t{jump.position} - 1, static_cast<std::uint8_t>(distance));
}

void Encoder::branchToSymbol(std::uint8_t opcode, object::Symbol symbol)
{
    std::uint8_t* out = code.start(5);
    code.addRelocation({.offset = code.size() + 1,
                        .addend = -4,
                        .symbol = symbol,
                        .kind = object::RelocationKind::X86Call32});
    *out++ = opcode;
    code.finish(writeNumber(out, 0, 4));
}

void Encoder::call(object::Symbol symbol)
{
    branchToSymbol(0xe8, symbol);
}

void Encoder::loadThreadPointer(Register reg)
{
    // The first word behind the segment register fs holds the address.
    std::uint8_t* out = code.start(1);
    *out = 0x64;
    code.finish(out + 1);
    emit(Form::MovRegRm, Width::Bits64, reg, Address{});
}

void Encoder::addThreadOffset(Register reg, object::Symbol symbol)
{
    // Too large for one byte, so the encoder leaves room for four.
    constexpr std::int64_t placeholder = 0x7fffffff;
    emitImmediate(Form::AddRmImm, Width::Bits64, reg, placeholder);
    code.write32(code.size() - 4, 0);
    code.addRelocation({.offset = code.size() - 4,
                        .symbol = symbol,
                        .kind = object::RelocationKind::X86ThreadOffset32});
}

void Encoder::jump(object::Symbol symbol)
{
    branchToSymbol(0xe9, symbol);
}

} // namespace blitz::x86
