// Runs the LIL programs in tests/lil/run and tests/lil/errors.

#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/expectations.hpp"
#include "support/test.hpp"

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>

namespace blitz::testing
{
namespace
{

using namespace lil;

const std::filesystem::path Folder = std::filesystem::path(BLITZ_TEST_FOLDER) / "lil";

struct Loaded
{
    std::unique_ptr<Module> module;
    std::string errors;
};

Loaded load(std::string text)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("test.lil", std::move(text));
    Diagnostics diagnostics;
    Loaded result{.module = parse(sources, file, diagnostics, *Target::parse("x86_64-linux-gnu")),
                  .errors = {}};
    if (result.module != nullptr)
    {
        verify(*result.module, diagnostics);
    }
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        result.errors += formatDiagnostic(diagnostic, sources);
    }
    return result;
}

const TestCase Programs("LIL: programs end as their comments say", [](Test& test)
{
    for (const std::filesystem::path& path : filesIn(Folder / "run"))
    {
        const std::string text = readFile(path);
        const Loaded loaded = load(text);
        if (!test.expectEqual(loaded.errors, std::string(), path.filename().string()))
        {
            continue;
        }
        // Printing and reading again must not change anything.
        const std::string printed = print(*loaded.module);
        const Loaded again = load(printed);
        test.expectEqual(again.errors, std::string(), "after printing");
        if (again.module != nullptr)
        {
            test.expectEqual(print(*again.module), printed, "printing twice");
        }

        for (const Module* module : {loaded.module.get(), again.module.get()})
        {
            for (const Expectation& expectation : findExpectations(text, "\nexport fn", '@'))
            {
                Interpreter interpreter(*module);
                const Symbol symbol = module->find(expectation.function);
                if (!test.expect(symbol.isValid(), expectation.function))
                {
                    continue;
                }
                const std::string outcome = describeOutcome(interpreter.call(symbol, {}));
                test.expect(matches(outcome, expectation.outcome),
                            std::format("{}: got `{}`, expected `{}`", expectation.function,
                                        outcome, expectation.outcome));
            }
        }
    }
});

const TestCase Errors("LIL: wrong programs give clear errors", [](Test& test)
{
    for (const std::filesystem::path& path : filesIn(Folder / "errors"))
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
