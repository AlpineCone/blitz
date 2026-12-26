// Compiles the LIL programs in tests/lil/run and compares them with the interpreter.

#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "native/nativeProgram.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace blitz::testing
{
namespace
{

using namespace lil;

std::unique_ptr<Module> load(const std::string& text, Diagnostics& diagnostics)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("test.lil", text);
    std::unique_ptr<Module> module =
        parse(sources, file, diagnostics, *Target::parse("x86_64-linux-gnu"));
    return module != nullptr && verify(*module, diagnostics) ? std::move(module) : nullptr;
}

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    std::erase(text, '\r');
    return text;
}

// The first name with an `@` in a text, without the `@`.
std::string firstName(std::string_view text)
{
    const std::size_t start = text.find('@') + 1;
    const auto isPart = [](char letter)
    { return std::isalnum(static_cast<unsigned char>(letter)) != 0 || letter == '_'; };
    const auto end =
        std::find_if_not(text.begin() + static_cast<std::ptrdiff_t>(start), text.end(), isPart);
    return {text.begin() + static_cast<std::ptrdiff_t>(start), end};
}

bool mentions(std::string_view text, const std::string& name)
{
    for (std::size_t place = text.find("@" + name); place != std::string_view::npos;
         place = text.find("@" + name, place + 1))
    {
        if (firstName(text.substr(place)) == name)
        {
            return true;
        }
    }
    return false;
}

// Takes functions out of a program, together with those that mention them.
std::string removeFunctions(std::string text, std::set<std::string>& names)
{
    for (bool hasChanged = true; hasChanged;)
    {
        hasChanged = false;
        for (std::size_t start = 0; start < text.size();)
        {
            const std::size_t end = std::min(text.find('\n', start), text.size() - 1) + 1;
            const std::string_view line = std::string_view(text).substr(start, end - start);
            if (!line.starts_with("fn ") && !line.starts_with("export fn "))
            {
                start = end;
                continue;
            }
            const std::size_t stop = text.find("\n}\n", start) + 3;
            const std::string_view whole = std::string_view(text).substr(start, stop - start);
            if (std::ranges::any_of(names,
                                    [&](const std::string& name) { return mentions(whole, name); }))
            {
                names.insert(firstName(line));
                text.erase(start, stop - start);
                hasChanged = true;
                continue;
            }
            start = stop;
        }
    }
    return text;
}

struct Selection
{
    // Nobody defines `@unknown`, so programs that call it cannot be linked.
    std::set<std::string> unsupported = {"unknown"};
    std::unique_ptr<Module> module = {};
};

// Leaves out the functions that cannot be compiled yet.
Selection selectSupported(Test& test, const std::string& text)
{
    Selection selection;
    Diagnostics diagnostics;
    const std::unique_ptr<Module> whole = load(text, diagnostics);
    if (!test.expect(whole != nullptr))
    {
        return selection;
    }
    static_cast<void>(buildObject(*whole, diagnostics));
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        test.expect(diagnostic.message.ends_with(" yet"), diagnostic.message);
        selection.unsupported.insert(firstName(diagnostic.message));
    }
    selection.module = load(removeFunctions(text, selection.unsupported), diagnostics);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        test.expect(false, diagnostic.message);
    }
    return selection;
}

// Addresses differ from run to run, and poison can be anything.
bool isComparable(const RuntimeValue& value)
{
    return !value.type.holdsPointers() && std::ranges::none_of(value.lanes, &Scalar::isPoison);
}

std::string bytesToHex(const std::string& output, std::size_t place)
{
    std::string text = "0x";
    for (std::size_t index = std::min(place + 8, output.size()); index > place; --index)
    {
        text += std::format("{:02x}", static_cast<std::uint8_t>(output[index - 1]));
    }
    return text;
}

void compare(Test& test, const Module& module, std::string_view name)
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
            // Every result takes 8 bytes.
            std::size_t place = 0;
            while (place < expected.output.size() &&
                   result.output.substr(place, 8) == expected.output.substr(place, 8))
            {
                place += 8;
            }
            test.expect(result.output == expected.output,
                        std::format("{}: result {} is {}, expected {}", name, place / 8,
                                    bytesToHex(result.output, place),
                                    bytesToHex(expected.output, place)));
        }
    }
}

const TestCase Programs("Native: programs do the same as in the interpreter", [](Test& test)
{
    std::string unsupported;
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(
             std::filesystem::path(BLITZ_TEST_FOLDER) / "lil" / "run"))
    {
        paths.push_back(entry.path());
    }
    std::ranges::sort(paths);
    for (const std::filesystem::path& path : paths)
    {
        const std::string text = readFile(path);
        Selection selection = selectSupported(test, text);
        selection.unsupported.erase("unknown");
        for (const std::string& name : selection.unsupported)
        {
            unsupported += name + " ";
        }
        if (selection.module == nullptr)
        {
            continue;
        }
        Module& module = *selection.module;
        std::vector<TestCall> returning;
        std::vector<std::string> trapping;
        for (std::uint32_t index = 0; index < module.symbolCount(); ++index)
        {
            const Symbol symbol(index);
            const Function* const function = module.function(symbol);
            if (function == nullptr || function->isDeclaration() ||
                !function->signature().parameters.empty())
            {
                continue;
            }
            Interpreter interpreter(module);
            const Outcome outcome = interpreter.call(symbol, {});
            if (outcome.kind == OutcomeKind::Returned &&
                std::ranges::all_of(outcome.values, isComparable))
            {
                returning.push_back({.function = symbol});
            }
            else if (outcome.kind == OutcomeKind::Trapped)
            {
                trapping.emplace_back(module.name(symbol));
            }
        }
        // A trap ends the program, so each one needs its own.
        for (const std::string& name : trapping)
        {
            Selection again = selectSupported(test, text);
            const TestCall call{.function = again.module->find(name)};
            addMain(*again.module, {&call, 1});
            compare(test, *again.module, name);
        }
        addMain(module, returning);
        compare(test, module, path.filename().string());
    }
    // Shorten this list when the code generators learn more.
    test.expectEqual(
        unsupported,
        std::string("bitcasts floatOperations intComparisons orderedComparisons "
                    "unorderedComparisons wideIntegers callsUnknown catches exceptions passesOn "
                    "throws uncaught uncaughtInNounwind longDouble chooses gathers laneByLane "
                    "maskedMemory movesLanes packsBools poisonLanes reduces scalable "));
});

} // namespace
} // namespace blitz::testing
