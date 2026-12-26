// Runs the HIL programs in tests/hil/run, in the interpreter and as executables, and checks the
// messages for the wrong ones in tests/hil/errors.

#include "blitz/hil/lower.hpp"
#include "blitz/hil/text.hpp"
#include "blitz/hil/verifier.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "native/nativeProgram.hpp"
#include "support/expectations.hpp"
#include "support/test.hpp"

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

struct Loaded
{
    std::unique_ptr<hil::Module> hil = nullptr;
    std::unique_ptr<lil::Module> lil = nullptr;
    std::string errors = {};
};

Loaded load(std::string text)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("test.hil", std::move(text));
    Diagnostics diagnostics;
    Loaded result;
    result.hil = hil::parse(sources, file, *Target::parse("x86_64-linux-gnu"), diagnostics);
    if (result.hil != nullptr && hil::verify(*result.hil, diagnostics))
    {
        result.lil = hil::lower(*result.hil, diagnostics);
    }
    if (result.lil != nullptr)
    {
        lil::verify(*result.lil, diagnostics);
    }
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        result.errors += formatDiagnostic(diagnostic, sources);
    }
    return result;
}

void checkPrinting(Test& test, const Loaded& loaded, const std::string& name)
{
    const std::string printed = hil::print(*loaded.hil);
    const Loaded again = load(printed);
    test.expectEqual(again.errors, std::string(), name + " after printing");
    if (again.lil != nullptr)
    {
        test.expectEqual(hil::print(*again.hil), printed, name + " printed twice");
        test.expectEqual(lil::print(*again.lil), lil::print(*loaded.lil),
                         name + " means the same after printing");
    }
}

void runExecutable(Test& test, const lil::Module& module, std::string_view name)
{
    const RunResult expected = interpret(module);
    for (const std::optional<CpuFeatures>& features : testedFeatures())
    {
        Diagnostics diagnostics;
        const auto executable = buildExecutable(module, diagnostics, {.features = features});
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            test.expect(false, std::format("{}: {}", name, diagnostic.message));
        }
        if (executable && CanRunNative)
        {
            const RunResult result = runNative(*executable);
            test.expectEqual(result.end, expected.end, name);
            test.expect(result.output == expected.output,
                        std::format("{}: the executable gives other results", name));
        }
    }
}

const TestCase Programs("HIL: programs end as their comments say", [](Test& test)
{
    for (const std::filesystem::path& path :
         filesIn(std::filesystem::path(BLITZ_TEST_FOLDER) / "hil" / "run"))
    {
        const std::string name = path.filename().string();
        const std::string text = readFile(path);
        const Loaded loaded = load(text);
        if (!test.expectEqual(loaded.errors, std::string(), name))
        {
            continue;
        }
        checkPrinting(test, loaded, name);
        const bool isCompiled = !text.starts_with("// Not compiled yet");
        std::vector<TestCall> returning;
        for (const Expectation& expectation : findExpectations(text, "\nexport ", ' '))
        {
            lil::Interpreter interpreter(*loaded.lil);
            const lil::Symbol symbol = loaded.lil->find(expectation.function);
            if (!test.expect(symbol.isValid(), expectation.function))
            {
                continue;
            }
            const lil::Outcome outcome = interpreter.call(symbol, {});
            const std::string actual = describeOutcome(outcome);
            test.expect(matches(actual, expectation.outcome),
                        std::format("{}: got `{}`, expected `{}`", expectation.function, actual,
                                    expectation.outcome));
            if (outcome.kind == lil::OutcomeKind::Returned)
            {
                returning.push_back({.function = symbol});
            }
            else if (outcome.kind == lil::OutcomeKind::Trapped && isCompiled)
            {
                // A trap ends the program, so each one needs its own.
                const Loaded alone = load(text);
                const TestCall call{.function = alone.lil->find(expectation.function)};
                addMain(*alone.lil, {&call, 1});
                runExecutable(test, *alone.lil, expectation.function);
            }
        }
        if (isCompiled && !returning.empty())
        {
            addMain(*loaded.lil, returning);
            runExecutable(test, *loaded.lil, name);
        }
    }
});

std::string repeat(std::string_view text, std::size_t count)
{
    std::string result;
    for (std::size_t index = 0; index < count; ++index)
    {
        result += text;
    }
    return result;
}

// Windows gives a program only one megabyte of stack.
const TestCase Nesting("HIL: deep nesting is no problem up to the limit", [](Test& test)
{
    const auto value = [](std::string_view left, std::string_view right, std::size_t count)
    {
        return std::format("i32 same(i32 a) {{ return a; }} export i32 f() {{ return {}1{}; }}\n",
                           repeat(left, count), repeat(right, count));
    };
    const auto block = [](std::string_view left, std::string_view right, std::size_t count)
    {
        return std::format("export i32 f() {{ i32 a = 1; {}{{}}{} return 1; }}\n",
                           repeat(left, count), repeat(right, count));
    };
    std::string constants = "const usize c0 = 1;\n";
    for (int index = 1; index < 400; ++index)
    {
        constants += std::format("const usize c{} = c{} + 1;\n", index, index - 1);
    }
    constants += "export i32 f() { [c399]i32 a = {}; a[399] = 1; return a[399]; }\n";
    const std::string programs[] = {
        value("(", ")", 990),
        value("same(", ")", 990),
        value("-", "", 990),
        value("", " + 1 - 1", 1900),
        block("{", "}", 990),
        block("if (a == 1) {", "}", 990),
        block("if (a == 0) {} else ", "", 990),
        std::format("void g({}i32 a) {{}} export i32 f() {{ return 1; }}\n", repeat("*", 990)),
        constants,
    };
    for (std::size_t index = 0; index < std::size(programs); ++index)
    {
        const std::string name = std::format("program {}", index);
        const Loaded loaded = load(programs[index]);
        if (test.expectEqual(loaded.errors, std::string(), name))
        {
            checkPrinting(test, loaded, name);
            lil::Interpreter interpreter(*loaded.lil);
            test.expectEqual(describeOutcome(interpreter.call(loaded.lil->find("f"), {})),
                             std::string("i32 1"), name);
        }
    }
    test.expect(load(value("(", ")", 5000)).errors.contains("nested too deeply"));
});

const TestCase Errors("HIL: wrong programs give clear errors", [](Test& test)
{
    for (const std::filesystem::path& path :
         filesIn(std::filesystem::path(BLITZ_TEST_FOLDER) / "hil" / "errors"))
    {
        for (const WrongProgram& program : findWrongPrograms(readFile(path)))
        {
            const Loaded loaded = load(program.text);
            test.expect(loaded.errors.contains(program.error),
                        std::format("expected `{}`, got `{}`", program.error, loaded.errors));
        }
    }
});

} // namespace
} // namespace blitz::testing
