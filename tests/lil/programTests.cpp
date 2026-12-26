// Runs the LIL programs in tests/lil/run and tests/lil/errors.

#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    std::erase(text, '\r'); // Git may have changed the line breaks.
    return text;
}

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

std::string describeOutcome(const Outcome& outcome)
{
    std::string text;
    switch (outcome.kind)
    {
    case OutcomeKind::Returned:
        for (const RuntimeValue& value : outcome.values)
        {
            text += text.empty() ? "" : ", ";
            text += value.toString();
        }
        return text;
    case OutcomeKind::Unwound:
        return "unwinds";
    case OutcomeKind::Trapped:
        return std::format(
            "trap {}",
            detailNames(DetailKind::TrapReason)[static_cast<std::size_t>(outcome.reason)]);
    case OutcomeKind::Undefined:
        return "undefined " + outcome.message;
    case OutcomeKind::LimitReached:
        return "limit " + outcome.message;
    case OutcomeKind::Unsupported:
        return "unsupported " + outcome.message;
    }
    return text;
}

// The start must match. The place in front of a message may be left out.
bool matches(std::string_view actual, std::string_view expected)
{
    const std::size_t space = expected.find(' ');
    const std::string_view first = expected.substr(0, space);
    const bool isMessage = first == "undefined" || first == "limit" || first == "unsupported";
    return isMessage ? actual.starts_with(first) && actual.ends_with(expected.substr(space + 1))
                     : actual == expected;
}

struct Expectation
{
    std::string function;
    std::string outcome;
};

// Finds every `// => outcome` line and the name of the function after it.
std::vector<Expectation> findExpectations(std::string_view text)
{
    constexpr std::string_view marker = "\n// => ";
    std::vector<Expectation> found;
    for (std::size_t start = text.find(marker); start != std::string_view::npos;
         start = text.find(marker, start + 1))
    {
        const std::size_t begin = start + marker.size();
        const std::size_t end = text.find('\n', begin);
        const std::size_t name = text.find('@', text.find("\nexport fn", end)) + 1;
        found.push_back({.function = std::string(text.substr(name, text.find('(', name) - name)),
                         .outcome = std::string(text.substr(begin, end - begin))});
    }
    return found;
}

std::vector<std::filesystem::path> filesIn(std::string_view folder)
{
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(
             std::filesystem::path(BLITZ_TEST_FOLDER) / "lil" / folder))
    {
        files.push_back(entry.path());
    }
    std::ranges::sort(files);
    return files;
}

const TestCase Programs("LIL: programs end as their comments say", [](Test& test)
{
    for (const std::filesystem::path& path : filesIn("run"))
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
            for (const Expectation& expectation : findExpectations(text))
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
    constexpr std::string_view marker = "\n---\n// error: ";
    for (const std::filesystem::path& path : filesIn("errors"))
    {
        const std::string text = readFile(path);
        for (std::size_t start = text.find(marker); start != std::string::npos;)
        {
            const std::size_t begin = start + marker.size();
            const std::size_t end = text.find('\n', begin);
            const std::size_t next = text.find(marker, end);
            const std::string expected = text.substr(begin, end - begin);
            const Loaded loaded = load(text.substr(end, next - end) + "\n");
            test.expect(loaded.errors.contains(expected),
                        std::format("expected `{}`, got `{}`", expected, loaded.errors));
            start = next;
        }
    }
});

} // namespace
} // namespace blitz::testing
