// Damages working programs at random. Whatever comes out must be rejected or run, never crash.

#include "blitz/hil/lower.hpp"
#include "blitz/hil/text.hpp"
#include "blitz/hil/verifier.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/damage.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace blitz::testing
{
namespace
{

std::unique_ptr<lil::Module> compile(const SourceManager& sources, SourceFile file,
                                     Diagnostics& diagnostics)
{
    const std::unique_ptr<hil::Module> module =
        hil::parse(sources, file, *Target::parse("x86_64-linux-gnu"), diagnostics);
    return module != nullptr && hil::verify(*module, diagnostics)
               ? hil::lower(*module, diagnostics, {.stepLimit = 5000})
               : nullptr;
}

const TestCase DamagedPrograms("HIL: damaged programs never crash", [](Test& test)
{
    constexpr int rounds = 1500;
    Random random(12);
    const std::vector<std::string> programs =
        readPrograms(std::filesystem::path(BLITZ_TEST_FOLDER) / "hil" / "run");
    int validCount = 0;
    for (int round = 0; round < rounds; ++round)
    {
        SourceManager sources;
        const SourceFile file =
            sources.addFile("damaged.hil", damage(random, programs[random.below(programs.size())]));
        Diagnostics diagnostics;
        const std::unique_ptr<lil::Module> module = compile(sources, file, diagnostics);
        test.expect((module != nullptr) != diagnostics.hasErrors(),
                    "every failure reports an error");
        // Whatever HIL accepts is valid LIL.
        test.expect(module == nullptr || lil::verify(*module, diagnostics),
                    std::format("round {} gives wrong LIL", round));
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            test.expect(!formatDiagnostic(diagnostic, sources).empty());
        }
        if (module == nullptr)
        {
            continue;
        }
        ++validCount;
        for (std::size_t index = 0; index < module->symbolCount(); ++index)
        {
            const lil::Symbol symbol(static_cast<std::uint32_t>(index));
            const lil::Function* function = module->function(symbol);
            if (function != nullptr && !function->isDeclaration() &&
                function->signature().parameters.empty())
            {
                lil::Interpreter interpreter(
                    *module, {.stepLimit = 2000, .memoryLimit = 1 << 20, .callDepthLimit = 50});
                static_cast<void>(interpreter.call(symbol, {}));
            }
        }
    }
    test.expect(validCount > rounds / 30, std::format("only {} programs ran", validCount));
});

} // namespace
} // namespace blitz::testing
