// Damages working programs at random. Whatever comes out must be rejected or run, never crash.

#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/damage.hpp"
#include "support/test.hpp"

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

const TestCase DamagedPrograms("LIL: damaged programs never crash", [](Test& test)
{
    constexpr int rounds = 1500;
    Random random(11);
    const std::vector<std::string> programs =
        readPrograms(std::filesystem::path(BLITZ_TEST_FOLDER) / "lil" / "run");
    int validCount = 0;
    for (int round = 0; round < rounds; ++round)
    {
        const std::string text = damage(random, programs[random.below(programs.size())]);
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
