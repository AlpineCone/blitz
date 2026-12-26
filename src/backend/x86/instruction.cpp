#include "backend/x86/instruction.hpp"

#include <array>

namespace blitz::x86
{
namespace
{

using enum Pattern;
using enum OpcodeMap;
using WR = WidthRule;
using IK = ImmediateKind;

// Makes the lines of the table read like a sentence.
struct Entry
{
    constexpr Entry(Form form, std::string_view name, Pattern pattern, std::uint8_t opcode)
        : info{.form = form, .name = name, .pattern = pattern, .opcode = opcode}
    {}

    constexpr Entry in(OpcodeMap map)
    {
        info.map = map;
        return *this;
    }

    constexpr Entry prefixed(Prefix prefix)
    {
        info.prefix = prefix;
        return *this;
    }

    constexpr Entry sized(WidthRule rule)
    {
        info.widthRule = rule;
        return *this;
    }

    constexpr Entry immediate(ImmediateKind kind)
    {
        info.immediate = kind;
        return *this;
    }

    constexpr Entry extended(std::uint8_t digit)
    {
        info.digit = digit;
        return *this;
    }

    constexpr Entry endingWith(std::uint8_t byte)
    {
        info.lastByte = byte;
        return *this;
    }

    constexpr Entry reading(std::uint8_t width)
    {
        info.rmWidth = width;
        return *this;
    }

    constexpr Entry vectors(bool reg, bool rm)
    {
        info.vectorReg = reg;
        info.vectorRm = rm;
        return *this;
    }

    FormInfo info;
};

constexpr std::array<FormInfo, FormCount> Forms = []
{
    std::array<FormInfo, FormCount> table{};
    std::size_t count = 0;
    const auto add = [&](const Entry& entry) { table[count++] = entry.info; };

    struct Arithmetic
    {
        Form first;
        std::string_view name;
    };
    std::uint8_t number = 0;
    for (const Arithmetic& group :
         {Arithmetic{Form::AddRmReg, "add"}, Arithmetic{Form::OrRmReg, "or"},
          Arithmetic{Form::AdcRmReg, "adc"}, Arithmetic{Form::SbbRmReg, "sbb"},
          Arithmetic{Form::AndRmReg, "and"}, Arithmetic{Form::SubRmReg, "sub"},
          Arithmetic{Form::XorRmReg, "xor"}, Arithmetic{Form::CmpRmReg, "cmp"}})
    {
        const auto at = [&](int offset)
        { return static_cast<Form>(static_cast<int>(group.first) + offset); };
        const auto opcode = static_cast<std::uint8_t>(number * 8);
        const auto next = static_cast<std::uint8_t>(opcode + 2);
        add(Entry(at(0), group.name, RmReg, opcode).sized(WR::Any));
        add(Entry(at(1), group.name, RegRm, next).sized(WR::Any));
        add(Entry(at(2), group.name, RmImm, 0x80)
                .sized(WR::Any)
                .immediate(IK::Shortest)
                .extended(number));
        ++number;
    }
    add(Entry(Form::TestRmReg, "test", RmReg, 0x84).sized(WR::Any));
    add(Entry(Form::TestRmImm, "test", RmImm, 0xf6).sized(WR::Any).immediate(IK::Full).extended(0));
    add(Entry(Form::MovRmReg, "mov", RmReg, 0x88).sized(WR::Any));
    add(Entry(Form::MovRegRm, "mov", RegRm, 0x8a).sized(WR::Any));
    add(Entry(Form::MovRmImm, "mov", RmImm, 0xc6).sized(WR::Any).immediate(IK::Full).extended(0));
    add(Entry(Form::MovRegImm, "mov", RegImm, 0xb8).immediate(IK::Full));
    add(Entry(Form::MovRegImm64, "movabs", RegImm, 0xb8).sized(WR::RexW).immediate(IK::Eight));
    add(Entry(Form::MovzxRegRm8, "movzx", RegRm, 0xb6).in(M0F).sized(WR::Wide).reading(8));
    add(Entry(Form::MovzxRegRm16, "movzx", RegRm, 0xb7).in(M0F).sized(WR::RexW).reading(16));
    add(Entry(Form::MovsxRegRm8, "movsx", RegRm, 0xbe).in(M0F).sized(WR::Wide).reading(8));
    add(Entry(Form::MovsxRegRm16, "movsx", RegRm, 0xbf).in(M0F).sized(WR::RexW).reading(16));
    add(Entry(Form::MovsxdRegRm32, "movsxd", RegRm, 0x63).sized(WR::RexW).reading(32));
    add(Entry(Form::Lea, "lea", RegRm, 0x8d).sized(WR::RexW));
    add(Entry(Form::XchgRmReg, "xchg", RmReg, 0x86).sized(WR::Any));
    add(Entry(Form::XaddRmReg, "xadd", RmReg, 0xc0).in(M0F).sized(WR::Any));
    add(Entry(Form::CmpxchgRmReg, "cmpxchg", RmReg, 0xb0).in(M0F).sized(WR::Any));
    add(Entry(Form::Cmpxchg16b, "cmpxchg16b", Rm, 0xc7)
            .in(M0F)
            .sized(WR::RexW)
            .extended(1)
            .reading(128));
    struct Unary
    {
        Form form;
        std::string_view name;
        std::uint8_t digit;
    };
    for (const auto& [form, name, digit] :
         {Unary{Form::Not, "not", 2}, Unary{Form::Neg, "neg", 3}, Unary{Form::Mul, "mul", 4},
          Unary{Form::Imul, "imul", 5}, Unary{Form::Div, "div", 6}, Unary{Form::Idiv, "idiv", 7}})
    {
        add(Entry(form, name, Rm, 0xf6).sized(WR::Any).extended(digit));
    }
    add(Entry(Form::ImulRegRm, "imul", RegRm, 0xaf).in(M0F).sized(WR::Wide));
    add(Entry(Form::ImulRegRmImm, "imul", RegRmImm, 0x69).sized(WR::Wide).immediate(IK::Shortest));
    add(Entry(Form::SignExtendRax, "cdq", None, 0x99).sized(WR::RexW));
    for (const auto& [form, name, digit] :
         {Unary{Form::RolCl, "rol", 0}, Unary{Form::RorCl, "ror", 1}, Unary{Form::ShlCl, "shl", 4},
          Unary{Form::ShrCl, "shr", 5}, Unary{Form::SarCl, "sar", 7}})
    {
        add(Entry(form, name, Rm, 0xd2).sized(WR::Any).extended(digit));
        add(Entry(static_cast<Form>(static_cast<int>(form) + 1), name, RmImm, 0xc0)
                .sized(WR::Any)
                .immediate(IK::Byte)
                .extended(digit));
    }
    add(Entry(Form::ShldCl, "shld", RmReg, 0xa5).in(M0F).sized(WR::Wide));
    add(Entry(Form::ShldImm, "shld", RmRegImm, 0xa4).in(M0F).sized(WR::Wide).immediate(IK::Byte));
    add(Entry(Form::ShrdCl, "shrd", RmReg, 0xad).in(M0F).sized(WR::Wide));
    add(Entry(Form::ShrdImm, "shrd", RmRegImm, 0xac).in(M0F).sized(WR::Wide).immediate(IK::Byte));
    add(Entry(Form::Bsf, "bsf", RegRm, 0xbc).in(M0F).sized(WR::Wide));
    add(Entry(Form::Bsr, "bsr", RegRm, 0xbd).in(M0F).sized(WR::Wide));
    add(Entry(Form::Tzcnt, "tzcnt", RegRm, 0xbc).in(M0F).prefixed(Prefix::PF3).sized(WR::Wide));
    add(Entry(Form::Lzcnt, "lzcnt", RegRm, 0xbd).in(M0F).prefixed(Prefix::PF3).sized(WR::Wide));
    add(Entry(Form::Popcnt, "popcnt", RegRm, 0xb8).in(M0F).prefixed(Prefix::PF3).sized(WR::Wide));
    add(Entry(Form::Bswap, "bswap", Reg, 0xc8).in(M0F).sized(WR::RexW));
    for (const auto& [form, name, digit] :
         {Unary{Form::BtRmImm, "bt", 4}, Unary{Form::BtsRmImm, "bts", 5},
          Unary{Form::BtrRmImm, "btr", 6}, Unary{Form::BtcRmImm, "btc", 7}})
    {
        add(Entry(form, name, RmImm, 0xba)
                .in(M0F)
                .sized(WR::Wide)
                .immediate(IK::Byte)
                .extended(digit));
    }
    add(Entry(Form::Cmovcc, "cmovcc", RegRm, 0x40).in(M0F).sized(WR::Wide));
    add(Entry(Form::Setcc, "setcc", Rm, 0x90).in(M0F).extended(0).reading(8));

    add(Entry(Form::Push, "push", Reg, 0x50).reading(64));
    add(Entry(Form::Pop, "pop", Reg, 0x58).reading(64));
    add(Entry(Form::PushRm, "push", Rm, 0xff).extended(6).reading(64));
    add(Entry(Form::PopRm, "pop", Rm, 0x8f).extended(0).reading(64));
    add(Entry(Form::CallRm, "call", Rm, 0xff).extended(2).reading(64));
    add(Entry(Form::JmpRm, "jmp", Rm, 0xff).extended(4).reading(64));
    add(Entry(Form::Ret, "ret", None, 0xc3));
    add(Entry(Form::Leave, "leave", None, 0xc9));
    add(Entry(Form::Ud1, "ud1", RegRm, 0xb9).in(M0F).sized(WR::RexW));
    add(Entry(Form::Ud2, "ud2", None, 0x0b).in(M0F));
    add(Entry(Form::Syscall, "syscall", None, 0x05).in(M0F));
    add(Entry(Form::Cld, "cld", None, 0xfc));
    add(Entry(Form::Std, "std", None, 0xfd));
    add(Entry(Form::RepMovsb, "rep movsb", None, 0xa4).prefixed(Prefix::PF3));
    add(Entry(Form::RepStosb, "rep stosb", None, 0xaa).prefixed(Prefix::PF3));
    add(Entry(Form::Mfence, "mfence", None, 0xae).in(M0F).endingWith(0xf0));
    add(Entry(Form::PrefetchT0, "prefetcht0", Rm, 0x18).in(M0F).extended(1).reading(8));
    add(Entry(Form::PrefetchW, "prefetchw", Rm, 0x0d).in(M0F).extended(1).reading(8));

    const auto addFloat =
        [&](Form form, std::string_view name, Pattern pattern, std::uint8_t opcode, Prefix prefix)
    {
        add(Entry(form, name, pattern, opcode)
                .in(M0F)
                .prefixed(prefix)
                .sized(WR::Float)
                .vectors(true, true));
    };
    const auto addPacked =
        [&](Form form, std::string_view name, Pattern pattern, std::uint8_t opcode)
    { add(Entry(form, name, pattern, opcode).in(M0F).reading(128).vectors(true, true)); };
    addFloat(Form::FloatLoad, "movs", RegRm, 0x10, Prefix::FloatScalar);
    addFloat(Form::FloatStore, "movs", RmReg, 0x11, Prefix::FloatScalar);
    addPacked(Form::MovapsRegRm, "movaps", RegRm, 0x28);
    addPacked(Form::MovapsRmReg, "movaps", RmReg, 0x29);
    addPacked(Form::MovupsRegRm, "movups", RegRm, 0x10);
    addPacked(Form::MovupsRmReg, "movups", RmReg, 0x11);
    add(Entry(Form::MovToVector, "mov", RegRm, 0x6e)
            .in(M0F)
            .prefixed(Prefix::P66)
            .sized(WR::RexW)
            .vectors(true, false));
    add(Entry(Form::MovFromVector, "mov", RmReg, 0x7e)
            .in(M0F)
            .prefixed(Prefix::P66)
            .sized(WR::RexW)
            .vectors(true, false));
    addFloat(Form::FloatAdd, "adds", RegRm, 0x58, Prefix::FloatScalar);
    addFloat(Form::FloatSub, "subs", RegRm, 0x5c, Prefix::FloatScalar);
    addFloat(Form::FloatMul, "muls", RegRm, 0x59, Prefix::FloatScalar);
    addFloat(Form::FloatDiv, "divs", RegRm, 0x5e, Prefix::FloatScalar);
    addFloat(Form::FloatMin, "mins", RegRm, 0x5d, Prefix::FloatScalar);
    addFloat(Form::FloatMax, "maxs", RegRm, 0x5f, Prefix::FloatScalar);
    addFloat(Form::FloatSqrt, "sqrts", RegRm, 0x51, Prefix::FloatScalar);
    addFloat(Form::FloatCompare, "ucomis", RegRm, 0x2e, Prefix::FloatPacked);
    addFloat(Form::FloatConvert, "cvts", RegRm, 0x5a, Prefix::FloatScalar);
    // Single precision has the opcode one below that of double precision.
    add(Entry(Form::FloatRound, "rounds", RegRmImm, 0x0a)
            .in(M0F3A)
            .prefixed(Prefix::P66)
            .sized(WR::Float)
            .immediate(IK::Byte)
            .vectors(true, true));
    add(Entry(Form::FloatMulAdd, "vfmadd231s", RegVexRm, 0xb9)
            .in(M0F38)
            .prefixed(Prefix::P66)
            .sized(WR::RexW)
            .vectors(true, true));
    const auto addConversion = [&](Form form, std::string_view name, std::uint8_t opcode,
                                   Prefix prefix, std::uint8_t rmWidth)
    {
        const bool fromInt = rmWidth == 0;
        add(Entry(form, name, RegRm, opcode)
                .in(M0F)
                .prefixed(prefix)
                .sized(WR::RexW)
                .reading(rmWidth)
                .vectors(fromInt, !fromInt));
    };
    addConversion(Form::IntToSingle, "cvtsi2ss", 0x2a, Prefix::PF3, 0);
    addConversion(Form::IntToDouble, "cvtsi2sd", 0x2a, Prefix::PF2, 0);
    addConversion(Form::SingleToInt, "cvttss2si", 0x2c, Prefix::PF3, 32);
    addConversion(Form::DoubleToInt, "cvttsd2si", 0x2c, Prefix::PF2, 64);
    addPacked(Form::Andps, "andps", RegRm, 0x54);
    addPacked(Form::Andnps, "andnps", RegRm, 0x55);
    addPacked(Form::Orps, "orps", RegRm, 0x56);
    addPacked(Form::Xorps, "xorps", RegRm, 0x57);

    const auto addX87 = [&](Form form, std::string_view name, std::uint8_t opcode,
                            std::uint8_t digit, std::uint8_t width)
    { add(Entry(form, name, Rm, opcode).extended(digit).reading(width)); };
    addX87(Form::X87LoadSingle, "fld", 0xd9, 0, 32);
    addX87(Form::X87LoadDouble, "fld", 0xdd, 0, 64);
    addX87(Form::X87LoadExtended, "fld", 0xdb, 5, 80);
    addX87(Form::X87AddSingle, "fadd", 0xd8, 0, 32);
    addX87(Form::X87StoreSingle, "fstp", 0xd9, 3, 32);
    addX87(Form::X87StoreDouble, "fstp", 0xdd, 3, 64);
    addX87(Form::X87StoreExtended, "fstp", 0xdb, 7, 80);
    addX87(Form::X87LoadControl, "fldcw", 0xd9, 5, 16);
    addX87(Form::X87StoreControl, "fnstcw", 0xd9, 7, 16);
    add(Entry(Form::X87StatusToAx, "fnstsw ax", None, 0xdf).endingWith(0xe0));
    add(Entry(Form::X87Remainder, "fprem", None, 0xd9).endingWith(0xf8));
    add(Entry(Form::X87Round, "frndint", None, 0xd9).endingWith(0xfc));
    add(Entry(Form::X87Pop, "fstp st(0)", None, 0xdd).endingWith(0xd8));
    return table;
}();

static_assert([]
{
    for (std::size_t index = 0; index < FormCount; ++index)
    {
        if (Forms[index].form != static_cast<Form>(index) || Forms[index].name.empty())
        {
            return false;
        }
    }
    return true;
}(), "the table must follow the order of the enum");

} // namespace

const FormInfo& formInfo(Form form)
{
    return Forms[static_cast<std::size_t>(form)];
}

} // namespace blitz::x86
