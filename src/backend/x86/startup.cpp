#include "backend/x86/startup.hpp"

#include "backend/x86/encoder.hpp"
#include "blitz/link/linkExecutable.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace blitz::x86
{
namespace
{

using enum Register;
using enum Width;

constexpr std::uint64_t ExitGroupCall = 231;
constexpr std::uint64_t ArchPrctlCall = 158;
constexpr std::uint64_t SetThreadPointer = 0x1002;

object::SectionData takeCode(const codegen::CodeBuffer& code)
{
    return {.name = ".text",
            .kind = object::SectionKind::Code,
            .alignment = 16,
            .bytes = {code.bytes().begin(), code.bytes().end()},
            .relocations = {code.relocations().begin(), code.relocations().end()}};
}

// Puts the initial variables on the stack, right below the place that fs will point to.
void writeThreadSetup(Encoder& encoder, object::Symbol description)
{
    // The description holds the address, the size in the file, the whole size and the alignment.
    encoder.emit(Form::Lea, Bits64, Rbx, Address::of(description));
    const auto field = [](int index) { return Address{.base = Rbx, .displacement = 8 * index}; };
    encoder.emit(Form::MovRegRm, Bits64, Rcx, field(2));
    encoder.emit(Form::MovRegRm, Bits64, Rdx, field(3));
    encoder.emit(Form::Neg, Bits64, Rdx);
    // r13 = the thread pointer. The words behind it belong to the system interface.
    encoder.emit(Form::Lea, Bits64, R13, Address{.base = Rsp, .displacement = -128});
    encoder.emit(Form::AndRegRm, Bits64, R13, Rdx);
    // The size is rounded up to the alignment: -(-size & -alignment).
    encoder.emitStore(Form::MovRmReg, Bits64, Rdi, Rcx);
    encoder.emit(Form::Neg, Bits64, Rdi);
    encoder.emit(Form::AndRegRm, Bits64, Rdi, Rdx);
    encoder.emit(Form::AddRegRm, Bits64, Rdi, R13);
    encoder.emitStore(Form::MovRmReg, Bits64, R14, Rdi);
    encoder.emitStore(Form::MovRmReg, Bits64, Rsp, Rdi);
    encoder.emit(Form::XorRegRm, Bits32, Rax, Rax);
    // Clears everything up to the end of the system's words.
    encoder.emit(Form::Lea, Bits64, Rcx, Address{.base = R13, .displacement = 64});
    encoder.emit(Form::SubRegRm, Bits64, Rcx, Rdi);
    encoder.emit(Form::RepStosb);
    encoder.emitStore(Form::MovRmReg, Bits64, Rdi, R14);
    encoder.emit(Form::MovRegRm, Bits64, Rsi, field(0));
    encoder.emit(Form::MovRegRm, Bits64, Rcx, field(1));
    encoder.emit(Form::RepMovsb);
    encoder.emitStore(Form::MovRmReg, Bits64, Address{.base = R13}, R13);
    encoder.loadConstant(Rax, ArchPrctlCall);
    encoder.loadConstant(Rdi, SetThreadPointer);
    encoder.emitStore(Form::MovRmReg, Bits64, Rsi, R13);
    encoder.emit(Form::Syscall);
}

} // namespace

object::Object makeLinuxStartup(const Target& target, bool hasThreadLocals)
{
    constexpr object::Symbol start(0);
    constexpr object::Symbol main(1);
    constexpr object::Symbol description(2);
    codegen::CodeBuffer code;
    Encoder encoder(code);
    // The kernel puts the number of arguments, their addresses and the environment here.
    encoder.emitStore(Form::MovRmReg, Bits64, R12, Rsp);
    encoder.emit(Form::XorRegRm, Bits32, Rbp, Rbp);
    if (hasThreadLocals)
    {
        writeThreadSetup(encoder, description);
    }
    encoder.emit(Form::MovRegRm, Bits64, Rdi, Address{.base = R12});
    encoder.emit(Form::Lea, Bits64, Rsi, Address{.base = R12, .displacement = 8});
    encoder.emit(Form::Lea, Bits64, Rdx,
                 Address{.base = Rsi, .index = Rdi, .scaleLog2 = 3, .displacement = 8});
    encoder.emitImmediate(Form::AndRmImm, Bits64, Rsp, -16);
    encoder.call(main);
    encoder.emitStore(Form::MovRmReg, Bits32, Rdi, Rax);
    encoder.loadConstant(Rax, ExitGroupCall);
    encoder.emit(Form::Syscall);
    encoder.emit(Form::Ud2);

    object::Object result{.target = target};
    result.sections.push_back(takeCode(code));
    result.symbols = {{.name = "_start",
                       .section = object::Section(0),
                       .size = code.size(),
                       .binding = object::Binding::Global,
                       .kind = object::SymbolKind::Function},
                      {.name = "main", .binding = object::Binding::Global}};
    check(result.symbols[start.index()].isDefined(), "the symbols are out of order");
    if (hasThreadLocals)
    {
        object::SectionData table{.name = ".rodata",
                                  .kind = object::SectionKind::ReadOnly,
                                  .alignment = 8,
                                  .bytes = std::vector<std::uint8_t>(32)};
        result.symbols.push_back({.name = "blitz.threads",
                                  .section = object::Section(1),
                                  .size = table.bytes.size(),
                                  .kind = object::SymbolKind::Data});
        for (const std::string_view name : {link::ThreadImageSymbol, link::ThreadImageSizeSymbol,
                                            link::ThreadSizeSymbol, link::ThreadAlignmentSymbol})
        {
            table.relocations.push_back({.offset = 8 * table.relocations.size(),
                                         .symbol = object::Symbol(result.symbols.size())});
            result.symbols.push_back(
                {.name = std::string(name), .binding = object::Binding::Global});
        }
        result.sections.push_back(std::move(table));
    }
    return result;
}

object::Object makeLinuxSystemCall(const Target& target)
{
    codegen::CodeBuffer code;
    Encoder encoder(code);
    const auto move = [&](Register to, Register from)
    { encoder.emitStore(Form::MovRmReg, Bits64, to, from); };
    move(Rax, Rdi);
    move(Rdi, Rsi);
    move(Rsi, Rdx);
    move(Rdx, Rcx);
    move(R10, R8);
    move(R8, R9);
    encoder.emit(Form::MovRegRm, Bits64, R9, Address{.base = Rsp, .displacement = 8});
    encoder.emit(Form::Syscall);
    encoder.emit(Form::Ret);
    object::Object result{.target = target};
    result.sections.push_back(takeCode(code));
    result.symbols.push_back({.name = "__blitz_syscall",
                              .section = object::Section(0),
                              .size = code.size(),
                              .binding = object::Binding::Global,
                              .kind = object::SymbolKind::Function});
    return result;
}

} // namespace blitz::x86
