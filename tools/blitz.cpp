#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/driver/build.hpp"
#include "blitz/driver/jit.hpp"
#include "blitz/hil/lower.hpp"
#include "blitz/hil/text.hpp"
#include "blitz/hil/verifier.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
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

void write(std::FILE* stream, std::string_view text)
{
    std::fwrite(text.data(), 1, text.size(), stream);
}

constexpr std::string_view Usage =
    "Usage:\n"
    "  blitz check <file>              Report every error in the file\n"
    "  blitz format <file>             Print the file in its usual form\n"
    "  blitz lower <file.hil>          Print the file as LIL\n"
    "  blitz run <file>                Run `main` in the interpreter\n"
    "  blitz jit <file>                Run `main` as machine code, without making a file\n"
    "  blitz build <file> [options]    Make a static executable that starts with `main`\n"
    "\n"
    "Files that end with `.hil` hold HIL, and all others hold LIL.\n"
    "\n"
    "Options of `build`:\n"
    "  -o <file>       Where to write the result\n"
    "  -c              Make an object file for another linker\n"
    "  --strip         Leave out the names of functions and variables\n"
    "  --cpu <name>    Use newer processor features, such as `x86-64-v3` or `native`\n";

int showUsage()
{
    write(stderr, Usage);
    return 2;
}

int fail(std::string_view message)
{
    write(stderr, std::format("error: {}\n", message));
    return 1;
}

// A program in one of the two languages.
struct Program
{
    std::unique_ptr<hil::Module> hil = nullptr; // Null for LIL.
    std::unique_ptr<lil::Module> lil = nullptr;
};

// Checks the whole program, and leaves out both parts if something is wrong.
Program load(const std::string& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        fail(std::format("cannot read {}", path));
        return {};
    }
    SourceManager sources;
    const SourceFile file =
        sources.addFile(path, std::string(std::istreambuf_iterator<char>(stream),
                                          std::istreambuf_iterator<char>()));
    Diagnostics diagnostics;
    Program program;
    if (path.ends_with(".hil"))
    {
        program.hil = hil::parse(sources, file, Target::host(), diagnostics);
        if (program.hil != nullptr && hil::verify(*program.hil, diagnostics))
        {
            program.lil = hil::lower(*program.hil, diagnostics);
        }
    }
    else
    {
        program.lil = lil::parse(sources, file, diagnostics, Target::host());
    }
    if (program.lil != nullptr)
    {
        lil::verify(*program.lil, diagnostics);
    }
    const bool hasErrors = diagnostics.hasErrors();
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        write(stderr, formatDiagnostic(diagnostic, sources));
    }
    return hasErrors ? Program() : std::move(program);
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
    // Of all system calls, only writing.
    interpreter.provide("__blitz_syscall",
                        [=](lil::Interpreter& running, Arguments arguments) -> lil::HostResult
    {
        const auto word = [&](std::size_t index)
        { return arguments[index].scalar().bits.toUnsigned().value_or(0); };
        if (word(0) != 1 || word(1) != 1)
        {
            return {.undefined = std::format("system call {} needs a real system", word(0))};
        }
        const auto bytes = running.memory().readBytes(
            {.bits = arguments[2].scalar().bits.resize(pointerBits, Signedness::Unsigned),
             .origin = lil::ExposedOrigin},
            word(3));
        if (!bytes)
        {
            return {.undefined = bytes.error().message};
        }
        write(stdout, std::string(bytes->begin(), bytes->end()));
        return {.values = {arguments[3]}};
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
        return fail("the file needs a function `main` without parameters");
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

int runInMemory(const lil::Module& module)
{
    Diagnostics diagnostics;
    Jit jit;
    if (!jit.add(module, diagnostics))
    {
        return fail(diagnostics.take().at(0).message);
    }
    auto* const start = jit.function<int()>("main");
    return start != nullptr ? start() : fail("the file needs a function `main` that is exported");
}

int build(const std::string& path, std::span<char* const> words)
{
    BuildOptions options;
    bool makesObject = false;
    std::string output;
    std::string_view cpu;
    for (std::size_t index = 0; index < words.size(); ++index)
    {
        const std::string_view word = words[index];
        const bool hasNext = index + 1 < words.size();
        if (word == "-c")
        {
            makesObject = true;
        }
        else if (word == "--strip")
        {
            options.strip = true;
        }
        else if (word == "-o" && hasNext)
        {
            output = words[++index];
        }
        else if (word == "--cpu" && hasNext)
        {
            cpu = words[++index];
        }
        else
        {
            return showUsage();
        }
    }
    const std::unique_ptr<lil::Module> module = load(path).lil;
    if (module == nullptr)
    {
        return 1;
    }
    if (!cpu.empty())
    {
        const Result<CpuFeatures> features = CpuFeatures::parse(module->target().arch, cpu);
        if (!features)
        {
            return fail(features.error().message);
        }
        options.features = *features;
    }
    if (output.empty())
    {
        output = std::filesystem::path(path).replace_extension(makesObject ? ".o" : "").string();
    }
    ThreadPool pool;
    options.executor = &pool;
    Diagnostics diagnostics;
    const auto content = makesObject ? buildObject(*module, diagnostics, options)
                                     : buildExecutable(*module, diagnostics, options);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        fail(diagnostic.message);
    }
    if (!content)
    {
        return 1;
    }
    std::ofstream stream(output, std::ios::binary);
    std::ranges::copy(*content, std::ostreambuf_iterator<char>(stream));
    stream.close();
    if (!stream)
    {
        return fail(std::format("cannot write {}", output));
    }
    if (!makesObject)
    {
        using std::filesystem::perms;
        std::error_code error;
        std::filesystem::permissions(output,
                                     perms::owner_exec | perms::group_exec | perms::others_exec,
                                     std::filesystem::perm_options::add, error);
        if (error)
        {
            return fail(std::format("cannot make {} executable", output));
        }
    }
    return 0;
}

int start(std::span<char* const> arguments)
{
    const std::string_view command = arguments.size() > 1 ? arguments[1] : "";
    if (command == "hformat")
    {
        std::ifstream stream(arguments[2], std::ios::binary);
        SourceManager sources;
        const SourceFile file =
            sources.addFile(arguments[2], std::string(std::istreambuf_iterator<char>(stream),
                                                      std::istreambuf_iterator<char>()));
        Diagnostics diagnostics;
        const auto module = hil::parse(sources, file, Target::host(), diagnostics);
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            write(stderr, formatDiagnostic(diagnostic, sources));
        }
        if (module == nullptr)
        {
            return 1;
        }
        write(stdout, hil::print(*module));
        return 0;
    }
    if (command == "build" && arguments.size() > 2)
    {
        return build(arguments[2], arguments.subspan(3));
    }
    constexpr std::string_view Commands[] = {"check", "format", "lower", "run", "jit"};
    if (arguments.size() != 3 || std::ranges::find(Commands, command) == std::end(Commands))
    {
        return showUsage();
    }
    const Program program = load(arguments[2]);
    if (program.lil == nullptr)
    {
        return 1;
    }
    if (command == "format" && program.hil != nullptr)
    {
        write(stdout, hil::print(*program.hil));
    }
    else if (command == "format" || command == "lower")
    {
        write(stdout, lil::print(*program.lil));
    }
    return command == "run" ? run(*program.lil) : command == "jit" ? runInMemory(*program.lil) : 0;
}

} // namespace
} // namespace blitz

int main(int argumentCount, char** arguments)
{
    return blitz::start({arguments, static_cast<std::size_t>(argumentCount)});
}
