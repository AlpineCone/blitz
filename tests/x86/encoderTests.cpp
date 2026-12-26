// Writes every machine instruction with many operands and compares the bytes with a list that
// was checked with LLVM's disassembler. After adding an instruction, run the program with
// `--print` to get the new list, and check it with tests/x86/checkEncodings.sh.

#include "backend/x86/encoder.hpp"
#include "support/test.hpp"

#include <array>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace x86;

constexpr std::array<std::string_view, 16> LongNames = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp",
                                                        "rsi", "rdi", "r8",  "r9",  "r10", "r11",
                                                        "r12", "r13", "r14", "r15"};

constexpr std::array<std::string_view, 16> Conditions = {
    "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};

std::string registerName(Register number, unsigned bits)
{
    const unsigned index = encoding(number);
    if (isVector(number))
    {
        return std::format("xmm{}", index);
    }
    const std::string_view name = LongNames[index];
    if (index >= 8)
    {
        const std::string_view suffix = bits == 64 ? "" : bits == 32 ? "d" : bits == 16 ? "w" : "b";
        return std::format("{}{}", name, suffix);
    }
    if (bits == 64)
    {
        return std::string(name);
    }
    if (bits == 32)
    {
        return std::format("e{}", name.substr(1));
    }
    if (bits == 16)
    {
        return std::string(name.substr(1));
    }
    return index < 4 ? std::format("{}l", name[1]) : std::format("{}l", name.substr(1));
}

std::string addressText(const Address& address)
{
    std::string text = "[";
    if (address.base != Register::None)
    {
        text += registerName(address.base, 64);
    }
    if (address.index != Register::None)
    {
        text += text.size() > 1 ? " + " : "";
        text += address.scaleLog2 != 0 ? std::format("{}*", 1 << address.scaleLog2) : "";
        text += registerName(address.index, 64);
    }
    if (text.size() == 1)
    {
        text += std::format("{}", address.displacement);
    }
    else if (address.displacement != 0)
    {
        text += address.displacement < 0 ? std::format(" - {}", -std::int64_t{address.displacement})
                                         : std::format(" + {}", address.displacement);
    }
    return text + "]";
}

std::string operandText(const RegisterOrMemory& operand, unsigned bits, bool hasSize = true)
{
    if (operand.isRegister())
    {
        return registerName(operand.direct, bits);
    }
    const std::string_view size = bits == 8     ? "byte ptr "
                                  : bits == 16  ? "word ptr "
                                  : bits == 32  ? "dword ptr "
                                  : bits == 64  ? "qword ptr "
                                  : bits == 80  ? "tbyte ptr "
                                  : bits == 128 ? "xmmword ptr "
                                                : "";
    return std::format("{}{}", hasSize ? size : "", addressText(operand.address));
}

// Lists instructions as lines of text: the bytes and what they should mean.
class Lister
{
public:
    std::string takeText() { return std::move(text); }

    void listAll()
    {
        for (std::size_t index = 0; index < FormCount; ++index)
        {
            const FormInfo& info = formInfo(static_cast<Form>(index));
            for (const Width width : widthsOf(info))
            {
                list(info, width);
            }
        }
        listOthers();
    }

private:
    static std::vector<Width> widthsOf(const FormInfo& info)
    {
        using enum Width;
        switch (info.widthRule)
        {
        case WidthRule::Any:
            return {Bits8, Bits16, Bits32, Bits64};
        case WidthRule::Wide:
            return info.rmWidth == 8 ? std::vector{Bits16, Bits32, Bits64}
                                     : std::vector{Bits16, Bits32, Bits64};
        case WidthRule::RexW:
            if (info.form == Form::Lea || info.form == Form::Cmpxchg16b ||
                info.form == Form::MovRegImm64 || info.form == Form::MovsxdRegRm32)
            {
                return {Bits64};
            }
            return {Bits32, Bits64};
        case WidthRule::Float:
            return {Bits32, Bits64};
        case WidthRule::Fixed:
            break;
        }
        return {Bits32};
    }

    static std::vector<Register> registersOf(bool isVector)
    {
        using enum Register;
        return isVector ? std::vector{Xmm0, Xmm5, Xmm12} : std::vector{Rax, Rsi, R13};
    }

    static std::vector<RegisterOrMemory> operandsOf(bool isVector)
    {
        std::vector<RegisterOrMemory> operands;
        for (const Register number : registersOf(isVector))
        {
            operands.emplace_back(number);
        }
        operands.emplace_back(Address{.base = Register::Rbp});
        operands.emplace_back(Address{.base = Register::R12, .displacement = -8});
        operands.emplace_back(Address{
            .base = Register::Rdx, .index = Register::R9, .scaleLog2 = 2, .displacement = 0x1234});
        return operands;
    }

    static std::vector<std::int64_t> valuesOf(ImmediateKind kind, Width width)
    {
        if (kind == ImmediateKind::Eight)
        {
            return {0x123456789abcdef};
        }
        if (kind == ImmediateKind::Byte || width == Width::Bits8)
        {
            return {3};
        }
        return width == Width::Bits16 ? std::vector<std::int64_t>{5, 0x1234}
                                      : std::vector<std::int64_t>{-7, 0x12345678};
    }

    static std::string fullName(const FormInfo& info, Width width)
    {
        std::string name(info.name);
        if (info.widthRule == WidthRule::Float)
        {
            name += width == Width::Bits64 ? 'd' : 's';
            if (info.form == Form::FloatConvert)
            {
                name = width == Width::Bits64 ? "cvtsd2ss" : "cvtss2sd";
            }
        }
        if (info.form == Form::MovToVector || info.form == Form::MovFromVector)
        {
            name += width == Width::Bits64 ? 'q' : 'd';
        }
        if (info.form == Form::SignExtendRax && width == Width::Bits64)
        {
            name = "cqo";
        }
        return name;
    }

    // Whether the processor accepts both a register and memory here.
    static bool accepts(const FormInfo& info, const RegisterOrMemory& rm)
    {
        switch (info.form)
        {
        case Form::Lea:
        case Form::Cmpxchg16b:
        case Form::PrefetchT0:
        case Form::PrefetchW:
        case Form::X87LoadSingle:
        case Form::X87LoadDouble:
        case Form::X87LoadExtended:
        case Form::X87AddSingle:
        case Form::X87StoreSingle:
        case Form::X87StoreDouble:
        case Form::X87StoreExtended:
        case Form::X87LoadControl:
        case Form::X87StoreControl:
            return !rm.isRegister();
        default:
            return true;
        }
    }

    void list(const FormInfo& info, Width width)
    {
        const std::string name = fullName(info, width);
        const unsigned regBits = bitCount(width);
        const unsigned rmBits = info.rmWidth != 0 ? info.rmWidth : regBits;
        if (info.pattern == Pattern::None)
        {
            encoder.emit(info.form, width);
            add(name);
            return;
        }
        if (info.pattern == Pattern::Reg || info.pattern == Pattern::RegImm)
        {
            for (const Register reg : registersOf(false))
            {
                if (info.pattern == Pattern::Reg)
                {
                    encoder.emit(info.form, width, reg);
                    add(std::format("{} {}", name, registerName(reg, rmBits)));
                    continue;
                }
                const bool isLong = info.immediate == ImmediateKind::Eight;
                const std::uint64_t value = isLong ? 0x123456789abcdef : 0x12345678;
                encoder.loadConstant(reg, value);
                add(std::format("{} {}, {}", name, registerName(reg, isLong ? 64 : 32), value));
            }
            return;
        }
        for (const RegisterOrMemory& rm : operandsOf(info.vectorRm))
        {
            if (accepts(info, rm))
            {
                listOperands(info, width, name, rm, regBits, rmBits);
            }
        }
    }

    void listOperands(const FormInfo& info, Width width, const std::string& name,
                      const RegisterOrMemory& rm, unsigned regBits, unsigned rmBits)
    {
        const std::string rmText = operandText(rm, rmBits, info.form != Form::Lea);
        switch (info.pattern)
        {
        case Pattern::Rm:
            listUnary(info, width, name, rm, rmText);
            return;
        case Pattern::RmImm:
            for (const std::int64_t value : valuesOf(info.immediate, width))
            {
                encoder.emitImmediate(info.form, width, rm, value);
                // LLVM shows the bits instead of the number for some instructions.
                const bool showsBits =
                    info.immediate == ImmediateKind::Full && width == Width::Bits32;
                add(std::format("{} {}, {}", name, rmText,
                                showsBits ? static_cast<std::uint32_t>(value) : value));
            }
            return;
        default:
            break;
        }
        for (const Register reg : registersOf(info.vectorReg))
        {
            const std::string regText = registerName(reg, regBits);
            if (info.pattern == Pattern::RegRm)
            {
                if (info.form == Form::Cmovcc)
                {
                    const auto condition =
                        static_cast<Condition>((encoding(reg) + rmText.size()) % 16);
                    encoder.moveIf(condition, width, reg, rm);
                    add(std::format("cmov{} {}, {}",
                                    Conditions[static_cast<std::size_t>(condition)], regText,
                                    rmText));
                    continue;
                }
                encoder.emit(info.form, width, reg, rm);
                add(std::format("{} {}, {}", name, regText, rmText));
            }
            else if (info.pattern == Pattern::RmReg)
            {
                encoder.emitStore(info.form, width, rm, reg);
                if (info.form == Form::XchgRmReg && rm.isRegister())
                {
                    add(std::format("{} {}, {}", name, regText, rmText));
                    continue;
                }
                const bool isShift = info.form == Form::ShldCl || info.form == Form::ShrdCl;
                add(std::format("{} {}, {}{}", name, rmText, regText, isShift ? ", cl" : ""));
            }
            else if (info.pattern == Pattern::RegVexRm)
            {
                encoder.multiplyAdd(width, reg, Register::Xmm9, rm);
                add(std::format("{}{} {}, xmm9, {}", name, width == Width::Bits64 ? 'd' : 's',
                                regText, rmText));
            }
            else
            {
                for (const std::int64_t value : valuesOf(info.immediate, width))
                {
                    encoder.emitImmediate(info.form, width, reg, rm, value);
                    const bool isRegFirst = info.pattern == Pattern::RegRmImm;
                    add(std::format("{} {}, {}, {}", name, isRegFirst ? regText : rmText,
                                    isRegFirst ? rmText : regText, value));
                }
            }
        }
    }

    void listUnary(const FormInfo& info, Width width, const std::string& name,
                   const RegisterOrMemory& rm, const std::string& rmText)
    {
        if (info.form == Form::Setcc)
        {
            for (std::size_t index = 0; index < Conditions.size(); ++index)
            {
                encoder.setIf(static_cast<Condition>(index), rm);
                add(std::format("set{} {}", Conditions[index], rmText));
            }
            return;
        }
        encoder.emit(info.form, width, rm);
        const bool isShiftByCl = info.opcode == 0xd2;
        add(std::format("{} {}{}", name, rmText, isShiftByCl ? ", cl" : ""));
    }

    // Every base register, every scale, and the special functions of the encoder.
    void listOthers()
    {
        for (unsigned number = 0; number < 16; ++number)
        {
            const auto base = static_cast<Register>(number);
            for (const std::int32_t displacement : {0, 127, -128, 128})
            {
                const Address plain{.base = base, .displacement = displacement};
                encoder.emit(Form::Lea, Width::Bits64, Register::Rdi, plain);
                add(std::format("lea rdi, {}", addressText(plain)));
                if (base == Register::Rsp)
                {
                    continue;
                }
                const Address scaled{.base = Register::R13,
                                     .index = base,
                                     .scaleLog2 = static_cast<std::uint8_t>(number & 3),
                                     .displacement = displacement};
                encoder.emit(Form::Lea, Width::Bits64, base, scaled);
                add(std::format("lea {}, {}", registerName(base, 64), addressText(scaled)));
            }
            encoder.emitStore(Form::MovRmReg, Width::Bits8, base, base);
            add(std::format("mov {0}, {0}", registerName(base, 8)));
        }
        for (const Address& absolute :
             {Address{.displacement = 0x1000},
              Address{.index = Register::R14, .scaleLog2 = 3, .displacement = 64}})
        {
            encoder.emit(Form::MovRegRm, Width::Bits32, Register::Rcx, absolute);
            add(std::format("mov ecx, {}", operandText(absolute, 32)));
        }
        for (const std::uint64_t value :
             {std::uint64_t{0}, std::uint64_t{0xffffffff}, std::uint64_t{0xffffffff80000000},
              std::uint64_t{0xffffffff7fffffff}, ~std::uint64_t{0}})
        {
            encoder.loadConstant(Register::R10, value);
            const auto isSmall = value <= 0xffffffff;
            const auto isLong = value == 0xffffffff7fffffff;
            add(std::format("{} {}, {}", isLong ? "movabs" : "mov", isSmall ? "r10d" : "r10",
                            isSmall ? static_cast<std::int64_t>(value)
                                    : static_cast<std::int64_t>(value)));
        }
        encoder.emitLocked(Form::XaddRmReg, Width::Bits16, Address{.base = Register::R8},
                           Register::Rdx);
        add("lock xadd word ptr [r8], dx");
        encoder.emitLocked(Form::Cmpxchg16b, Width::Bits64, Address{.base = Register::Rdi});
        add("lock cmpxchg16b xmmword ptr [rdi]");
    }

    void add(std::string_view meaning)
    {
        std::string line;
        for (const std::uint8_t byte : buffer.bytes())
        {
            line += std::format("{:02x}", byte);
        }
        text += std::format("{} {}\n", line, meaning);
        buffer.clear();
    }

    codegen::CodeBuffer buffer;
    Encoder encoder{buffer};
    std::string text;
};

const TestCase KnownEncodings("x86: every instruction has the right bytes", [](Test& test)
{
    Lister lister;
    lister.listAll();
    const std::string actual = lister.takeText();
    std::ifstream stream(BLITZ_TEST_FOLDER "/x86/encodings.txt", std::ios::binary);
    std::string expected(std::istreambuf_iterator<char>(stream), {});
    std::erase(expected, '\r');
    std::size_t start = 0;
    std::size_t line = 1;
    while (start < actual.size() || start < expected.size())
    {
        const std::string left =
            actual.substr(std::min(start, actual.size()), actual.find('\n', start) - start);
        const std::string right =
            expected.substr(std::min(start, expected.size()), expected.find('\n', start) - start);
        if (!test.expectEqual(left, right, std::format("line {}", line)))
        {
            std::ofstream(BLITZ_ENCODINGS_OUTPUT, std::ios::binary) << actual;
            test.expect(false, "wrote the new list to " BLITZ_ENCODINGS_OUTPUT);
            break;
        }
        start += left.size() + 1;
        ++line;
    }
});

const TestCase Jumps("x86: jumps reach their labels", [](Test& test)
{
    codegen::CodeBuffer buffer;
    Encoder encoder(buffer);
    const Label start = encoder.newLabel();
    const Label end = encoder.newLabel();
    encoder.bind(start);
    encoder.jump(end);                                           // At 0, 5 bytes.
    encoder.jumpIf(Condition::Equal, end);                       // At 5, 6 bytes.
    encoder.jump(start);                                         // At 11, 2 bytes.
    const ShortJump skip = encoder.jumpShortIf(Condition::Less); // At 13, 2 bytes.
    encoder.emit(Form::Ret);                                     // At 15.
    encoder.bind(skip);
    encoder.bind(end); // At 16.
    for (int count = 0; count < 200; ++count)
    {
        encoder.emit(Form::Ret);
    }
    encoder.jumpIf(Condition::Below, start); // At 216, 6 bytes.
    const std::vector<std::uint8_t> expected = {0xe9, 11, 0, 0,    0,    0x0f, 0x84, 5,
                                                0,    0,  0, 0xeb, 0xf3, 0x7c, 1,    0xc3};
    const auto bytes = buffer.bytes();
    for (std::size_t index = 0; index < expected.size(); ++index)
    {
        test.expectEqual(bytes[index], expected[index], std::format("byte {}", index));
    }
    test.expectEqual(buffer.read32(218), static_cast<std::uint32_t>(-222));
});

const TestCase References("x86: references to symbols", [](Test& test)
{
    codegen::CodeBuffer buffer;
    Encoder encoder(buffer);
    const object::Symbol symbol(3);
    encoder.emit(Form::Lea, Width::Bits64, Register::Rax, Address::of(symbol, 8));
    encoder.emitImmediate(Form::CmpRmImm, Width::Bits32, Address::of(symbol), 1000);
    encoder.call(symbol);
    const auto relocations = buffer.relocations();
    using enum object::RelocationKind;
    test.expectEqual(relocations.size(), std::size_t{3});
    test.expect(relocations[0] == object::Relocation{3, 4, symbol, Relative32});
    test.expect(relocations[1] == object::Relocation{9, -8, symbol, Relative32});
    test.expect(relocations[2] == object::Relocation{18, -4, symbol, X86Call32});
});

} // namespace
} // namespace blitz::testing
