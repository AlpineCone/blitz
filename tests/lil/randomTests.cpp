// Builds random functions and checks that every way to store and order them means the same.

#include "blitz/lil/builder.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/randomOperations.hpp"
#include "support/test.hpp"

#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

class Generator : public OperationGenerator
{
public:
    explicit Generator(std::uint64_t seed)
        : OperationGenerator(seed, false), module(*Target::parse("aarch64-linux"))
    {
        Signature observe{.isVariadic = true};
        observer = module.addFunction("observe", observe, Linkage::Export).symbol();
        function = &module.addFunction("f", {}, Linkage::Export);
    }

    // Two chains of blocks that join, with pure operations in each.
    void run()
    {
        const Block entry = function->addEntry();
        const Block left = function->addBlock();
        const Block right = function->addBlock();
        const Block join = function->addBlock();
        Builder builder(*function, entry);
        addOperations(builder, 20);
        const std::vector<Value> shared = values;
        std::vector<Type> types;
        for (std::size_t index = 0; index < 4; ++index)
        {
            types.push_back(anyType());
            function->addParameter(join, types.back());
        }
        const Value condition = builder.unary(Opcode::Freeze, pick(Type::boolean()));
        builder.branch(condition, {.block = left}, {.block = right});
        for (const Block block : {left, right})
        {
            values = shared;
            builder.setBlock(block);
            addOperations(builder, 10);
            SmallVector<Value, 4> arguments;
            for (const Type type : types)
            {
                arguments.push(pick(type));
            }
            builder.jump(join, arguments);
        }
        values = shared;
        for (const Value parameter : function->parameters(join))
        {
            values.push_back(parameter);
        }
        builder.setBlock(join);
        addOperations(builder, 20);
        builder.call(observer, values);
        builder.ret();
    }

    Module module;
    using OperationGenerator::function;

private:
    Symbol observer;
};

std::string check(const Module& module)
{
    Diagnostics diagnostics;
    verify(module, diagnostics);
    std::string text;
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        text += diagnostic.message + "\n";
    }
    return text;
}

// Everything that the function passes to `@observe`.
std::string observe(const Module& module)
{
    std::string seen;
    Interpreter interpreter(module);
    interpreter.provide("observe", [&](Interpreter&, std::span<const RuntimeValue> arguments)
    {
        for (const RuntimeValue& argument : arguments)
        {
            seen += argument.toString() + "\n";
        }
        return HostResult{};
    });
    const Outcome outcome = interpreter.call(module.find("f"), {});
    return outcome.kind == OutcomeKind::Returned ? seen : outcome.message;
}

std::unique_ptr<Module> readAgain(Test& test, const std::string& text)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("random.lil", text);
    Diagnostics diagnostics;
    std::unique_ptr<Module> module = parse(sources, file, diagnostics);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        test.expect(false, formatDiagnostic(diagnostic, sources));
    }
    return module;
}

const TestCase RandomFunctions("LIL: random functions survive printing and floating", [](Test& test)
{
    constexpr std::uint64_t rounds = 400;
    for (std::uint64_t seed = 0; seed < rounds; ++seed)
    {
        Generator generator(seed);
        generator.run();
        Function& function = *generator.function;
        if (!test.expectEqual(check(generator.module), std::string(), std::format("seed {}", seed)))
        {
            continue;
        }
        const std::string expected = observe(generator.module);
        const std::string text = print(generator.module);
        if (const std::unique_ptr<Module> again = readAgain(test, text))
        {
            test.expectEqual(print(*again), text, std::format("seed {}, text", seed));
            test.expectEqual(observe(*again), expected, std::format("seed {}, read", seed));
        }

        // Take some or all of the pure operations out of their blocks.
        for (const Block block : function.blocks())
        {
            for (const Instruction instruction : function.instructions(block))
            {
                if (operationInfo(function.opcode(instruction)).isPure() &&
                    (seed % 2 == 0 || generator.random.flip()))
                {
                    function.detach(instruction);
                }
            }
        }
        test.expectEqual(check(generator.module), std::string(),
                         std::format("seed {}, floating", seed));
        test.expectEqual(observe(generator.module), expected,
                         std::format("seed {}, floating", seed));
        const std::string floatingText = print(generator.module);
        if (const std::unique_ptr<Module> again = readAgain(test, floatingText))
        {
            test.expectEqual(print(*again), floatingText,
                             std::format("seed {}, floating text", seed));
            test.expectEqual(observe(*again), expected,
                             std::format("seed {}, floating read", seed));
        }
    }
});

} // namespace
} // namespace blitz::testing
