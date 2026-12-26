// Damages working programs at random. Whatever comes out must be rejected or run, never crash.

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
#include <utility>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

std::vector<std::string> readPrograms()
{
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(
             std::filesystem::path(BLITZ_TEST_FOLDER) / "lil" / "run"))
    {
        paths.push_back(entry.path());
    }
    std::ranges::sort(paths);
    std::vector<std::string> programs;
    for (const std::filesystem::path& path : paths)
    {
        std::ifstream stream(path, std::ios::binary);
        programs.emplace_back(std::istreambuf_iterator<char>(stream),
                              std::istreambuf_iterator<char>());
        std::erase(programs.back(), '\r');
    }
    return programs;
}

// A piece of text between two spaces or line breaks.
std::pair<std::size_t, std::size_t> anyWord(Random& random, const std::string& text)
{
    const std::size_t start = text.find_first_not_of(" \n", random.below(text.size()));
    const std::size_t begin = start == std::string::npos ? 0 : start;
    const std::size_t end = std::min(text.find_first_of(" \n", begin), text.size());
    return {begin, end - begin};
}

void damage(Random& random, std::string& text)
{
    const auto [start, length] = anyWord(random, text);
    const auto [otherStart, otherLength] = anyWord(random, text);
    const std::string other = text.substr(otherStart, otherLength);
    switch (random.below(5))
    {
    case 0:
        text.erase(start, length);
        break;
    case 1:
        text.insert(start, other + " ");
        break;
    case 2:
        text.erase(start + random.below(length), 1);
        break;
    case 3:
    {
        constexpr std::string_view characters = "(){}<>[],:=*%@.-0129ian\"\\/";
        text.insert(start + random.below(length), 1, characters[random.below(characters.size())]);
        break;
    }
    default:
        text.replace(start, length, other);
        break;
    }
}

const TestCase DamagedPrograms("LIL: damaged programs never crash", [](Test& test)
{
    constexpr int rounds = 1500;
    Random random(11);
    const std::vector<std::string> programs = readPrograms();
    int validCount = 0;
    for (int round = 0; round < rounds; ++round)
    {
        std::string text = programs[random.below(programs.size())];
        for (std::uint64_t count = 1 + random.below(3); count > 0; --count)
        {
            damage(random, text);
        }
        SourceManager sources;
        const SourceFile file = sources.addFile("damaged.lil", text);
        Diagnostics diagnostics;
        const std::unique_ptr<Module> module = parse(sources, file, diagnostics);
        const bool isValid = module != nullptr && verify(*module, diagnostics);
        test.expect(isValid != diagnostics.hasErrors(), "every failure reports an error");
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            test.expect(!formatDiagnostic(diagnostic, sources).empty());
        }
        if (!isValid)
        {
            continue;
        }
        ++validCount;
        test.expect(!print(*module).empty());
        for (std::size_t index = 0; index < module->symbolCount(); ++index)
        {
            const Function* function = module->function(Symbol(index));
            if (function != nullptr && function->signature().parameters.empty())
            {
                Interpreter interpreter(
                    *module, {.stepLimit = 2000, .memoryLimit = 1 << 20, .callDepthLimit = 50});
                (void)interpreter.call(Symbol(index), {});
            }
        }
    }
    test.expect(validCount > rounds / 20, std::format("only {} programs ran", validCount));
});

} // namespace
} // namespace blitz::testing
