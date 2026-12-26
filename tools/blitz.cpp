#include "blitz/base/diagnostics.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"

#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz
{
namespace
{

constexpr std::string_view Usage = "Usage:\n"
                                   "  blitz check <file.lil>   Report every error in the file\n"
                                   "  blitz format <file.lil>  Print the file in its usual form\n"
                                   "  blitz run <file.lil>     Run `@main` in the interpreter\n";

void write(std::FILE* stream, std::string_view text)
{
    std::fwrite(text.data(), 1, text.size(), stream);
}

int fail(std::string_view message)
{
    write(stderr, std::format("error: {}\n", message));
    return 1;
}

std::unique_ptr<lil::Module> load(const std::string& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        fail(std::format("cannot read {}", path));
        return nullptr;
    }
    SourceManager sources;
    const SourceFile file =
        sources.addFile(path, std::string(std::istreambuf_iterator<char>(stream),
                                          std::istreambuf_iterator<char>()));
    Diagnostics diagnostics;
    std::unique_ptr<lil::Module> module = lil::parse(sources, file, diagnostics, Target::host());
    if (module != nullptr)
    {
        lil::verify(*module, diagnostics);
    }
    const bool hasErrors = diagnostics.hasErrors();
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        write(stderr, formatDiagnostic(diagnostic, sources));
    }
    return hasErrors ? nullptr : std::move(module);
}

// Defines the few functions of the C library that small programs need.
void provideLibrary(lil::Interpreter& interpreter, const DataLayout& layout)
{
    using Arguments = std::span<const lil::RuntimeValue>;
    const std::uint32_t pointerBits = layout.pointerBits();
    interpreter.provide("putchar", [](lil::Interpreter&, Arguments arguments) -> lil::HostResult
    {
        const std::uint64_t code = arguments[0].scalar().bits.toUnsigned().value_or(0);
        std::fputc(static_cast<unsigned char>(code), stdout);
        return {.values = {arguments[0]}};
    });
    interpreter.provide("puts",
                        [=](lil::Interpreter& running, Arguments arguments) -> lil::HostResult
    {
        std::string text;
        for (lil::Scalar position = arguments[0].scalar();;
             position.bits += WideInt::one(pointerBits))
        {
            const auto byte = running.memory().readBytes(position, 1);
            if (!byte)
            {
                return {.undefined = byte.error().message};
            }
            if (byte->front() == 0)
            {
                break;
            }
            text += static_cast<char>(byte->front());
        }
        write(stdout, text + "\n");
        return {.values = {lil::RuntimeValue::integer(32, 0)}};
    });
    interpreter.provide("malloc",
                        [=](lil::Interpreter& running, Arguments arguments) -> lil::HostResult
    {
        const std::uint64_t size = arguments[0].scalar().bits.toUnsigned().value_or(0);
        const auto memory = running.memory().allocate(size, 16, "memory from `malloc`");
        return {.values = {lil::RuntimeValue(
                    lil::Type::pointer(),
                    memory.value_or(lil::Scalar{.bits = WideInt::zero(pointerBits)}))}};
    });
    interpreter.provide("free",
                        [](lil::Interpreter& running, Arguments arguments) -> lil::HostResult
    {
        const lil::Scalar& pointer = arguments[0].scalar();
        if (!pointer.bits.isZero())
        {
            if (const auto freed = running.memory().free(pointer); !freed)
            {
                return {.undefined = freed.error().message};
            }
        }
        return {};
    });
    interpreter.provide("abort", [](lil::Interpreter&, Arguments) -> lil::HostResult
    { return {.trap = lil::TrapReason::Explicit}; });
}

int run(const lil::Module& module)
{
    const lil::Symbol symbol = module.find("main");
    const lil::Function* function = symbol.isValid() ? module.function(symbol) : nullptr;
    if (function == nullptr || !function->signature().parameters.empty())
    {
        return fail("the file needs a function `@main` without parameters");
    }
    lil::Interpreter interpreter(module);
    provideLibrary(interpreter, module.layout());
    const lil::Outcome outcome = interpreter.call(symbol, {});
    if (outcome.kind != lil::OutcomeKind::Returned)
    {
        std::fflush(stdout);
        return fail(outcome.message);
    }
    if (outcome.values.size() == 1 && outcome.values[0].type.isInt())
    {
        // Like a real program, the result becomes the exit code.
        const WideInt code = outcome.values[0].scalar().bits.resize(8, Signedness::Unsigned);
        return static_cast<int>(code.toUnsigned().value_or(0));
    }
    return 0;
}

int start(std::span<char* const> arguments)
{
    if (arguments.size() != 3)
    {
        write(stderr, Usage);
        return 2;
    }
    const std::string_view command = arguments[1];
    if (command != "check" && command != "format" && command != "run")
    {
        write(stderr, Usage);
        return 2;
    }
    const std::unique_ptr<lil::Module> module = load(arguments[2]);
    if (module == nullptr)
    {
        return 1;
    }
    if (command == "format")
    {
        write(stdout, lil::print(*module));
    }
    return command == "run" ? run(*module) : 0;
}

} // namespace
} // namespace blitz

int main(int argumentCount, char** arguments)
{
    return blitz::start({arguments, static_cast<std::size_t>(argumentCount)});
}
