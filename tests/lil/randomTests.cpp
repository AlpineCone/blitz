// Builds random functions and checks that every way to store and order them means the same.

#include "blitz/lil/builder.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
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

class Generator
{
public:
    explicit Generator(std::uint64_t seed) : random(seed), module(*Target::parse("aarch64-linux"))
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

    Random random;
    Module module;
    Function* function;

private:
    Type anyScalar()
    {
        constexpr std::uint32_t widths[] = {1, 1, 3, 8, 17, 32, 64, 64, 128, 200};
        return random.below(3) == 0 ? Type::floatingPoint(static_cast<FloatKind>(random.below(6)))
                                    : Type::integer(widths[random.below(std::size(widths))]);
    }

    Type anyType()
    {
        const Type scalar = anyScalar();
        const std::uint64_t choice = random.below(8);
        return choice < 5    ? scalar
               : choice == 5 ? Type::vector(scalar, 2, true)
                             : Type::vector(scalar, static_cast<std::uint32_t>(choice - 4));
    }

    Value scalarConstant(Type type)
    {
        if (random.below(20) == 0)
        {
            return function->poison(type);
        }
        if (type.isFloat())
        {
            const std::uint32_t width = floatFormat(type.floatKind()).bits;
            const std::uint64_t words[] = {random.next(), random.next()};
            constexpr double usual[] = {0.0, -0.0, 1.0, -2.5, 1e6, 0.1};
            return random.flip()
                       ? function->floatConstant(type, usual[random.below(std::size(usual))])
                       : function->floatConstant(
                             type, FloatValue::fromBits(type.floatKind(), {width, words}));
        }
        if (random.flip())
        {
            return function->intConstant(type, static_cast<std::int64_t>(random.below(5)) - 2);
        }
        std::vector<std::uint64_t> words((type.intWidth() + 63) / 64);
        for (std::uint64_t& word : words)
        {
            word = random.next();
        }
        return function->intConstant(type, WideInt(type.intWidth(), words));
    }

    Value constant(Type type)
    {
        if (!type.isVector())
        {
            return scalarConstant(type);
        }
        if (type.isScalable() || random.below(3) == 0)
        {
            return function->splatConstant(type, scalarConstant(type.element()));
        }
        SmallVector<Value, 4> lanes;
        for (std::uint32_t lane = 0; lane < type.laneCount(); ++lane)
        {
            lanes.push(scalarConstant(type.element()));
        }
        return function->vectorConstant(type, lanes);
    }

    // A value of the type that already exists, or else a constant.
    Value pick(Type type)
    {
        for (std::size_t tries = 0; tries < 12 && !values.empty(); ++tries)
        {
            const Value value = values[random.below(values.size())];
            if (function->type(value) == type)
            {
                return value;
            }
        }
        return constant(type);
    }

    // A type that the conversion accepts as its source, or an invalid one.
    Type sourceType(Opcode opcode, Type type)
    {
        const Type other = type.withElement(anyScalar());
        switch (opcode)
        {
        case Opcode::Bitcast:
            return Type::integer(type.elementBits(64)) == type.element()
                       ? type.withElement(floatOfSize(type.intWidth()))
                       : type.withElement(Type::integer(type.elementBits(64)));
        case Opcode::Trunc:
            return other.holdsInts() && other.intWidth() > type.intWidth() ? other : Type();
        case Opcode::SExt:
        case Opcode::ZExt:
            return other.holdsInts() && other.intWidth() < type.intWidth() ? other : Type();
        case Opcode::FConvert:
            return other.holdsFloats() && other != type ? other : Type();
        case Opcode::IToFS:
        case Opcode::IToFU:
            return other.holdsInts() ? other : Type();
        case Opcode::FToIS:
        case Opcode::FToIU:
            return other.holdsFloats() ? other : Type();
        default:
            return {};
        }
    }

    static Type floatOfSize(std::uint32_t bits)
    {
        return bits == 32    ? Type::floatingPoint(FloatKind::F32)
               : bits == 64  ? Type::floatingPoint(FloatKind::F64)
               : bits == 128 ? Type::floatingPoint(FloatKind::F128)
                             : Type::integer(bits);
    }

    Flags anyFlags(Flags allowed)
    {
        Flags chosen;
        for (std::uint32_t bit = 0; bit < 17; ++bit)
        {
            const Flag flag = static_cast<Flag>(1U << bit);
            if (allowed.has(flag) && random.below(6) == 0)
            {
                chosen |= flag;
            }
        }
        return chosen;
    }

    void addOperations(Builder& builder, std::size_t count)
    {
        for (std::size_t made = 0; made < count;)
        {
            const auto opcode = static_cast<Opcode>(1 + random.below(OpcodeCount - 1));
            made += static_cast<std::size_t>(addOperation(builder, opcode));
        }
    }

    // Returns false when the random choices do not fit together.
    bool addOperation(Builder& builder, Opcode opcode)
    {
        const OperationInfo& operation = operationInfo(opcode);
        const Type type = anyType();
        if (!operation.isPure() || !acceptsType(operation, type) ||
            (opcode == Opcode::ByteSwap && type.intWidth() % 8 != 0))
        {
            return false;
        }
        if (opcode == Opcode::Shuffle)
        {
            if (type.isScalable())
            {
                return false;
            }
            const Type source = Type::vector(type.element(), 3);
            SmallVector<std::uint32_t, 4> lanes;
            for (std::uint32_t lane = 0; lane < type.laneCount(); ++lane)
            {
                const std::uint64_t choice = random.below(7);
                lanes.push(choice == 6 ? PoisonLane : static_cast<std::uint32_t>(choice));
            }
            values.push_back(builder.shuffle(pick(source), pick(source), lanes));
            return true;
        }
        InstructionInfo info{.opcode = opcode, .flags = anyFlags(operation.flags), .type = type};
        if (operation.detail != DetailKind::None)
        {
            info.detail =
                static_cast<std::uint8_t>(random.below(detailNames(operation.detail).size()));
        }
        if (opcode == Opcode::Reduce)
        {
            const auto kind = info.detailAs<CombineKind>();
            const bool isFloat = detailNames(DetailKind::Reduction)[info.detail].starts_with('f');
            if (isFloat != type.holdsFloats() || kind > CombineKind::FMaxNum)
            {
                return false;
            }
            info.flags = {};
        }
        if (opcode == Opcode::FClass)
        {
            info.immediate = 1 + random.below(1023);
        }
        SmallVector<Value, 3> operands;
        for (std::size_t index = 0; index < operation.operandCount(); ++index)
        {
            const TypeRule rule = operation.operands[index];
            const Type wanted =
                rule == TypeRule::Condition
                    ? (random.flip() ? Type::boolean() : type.withElement(Type::boolean()))
                : rule == TypeRule::Free ? sourceType(opcode, type)
                                         : typeForRule(rule, type, 64);
            if (!wanted.isValid())
            {
                return false;
            }
            operands.push(pick(wanted));
        }
        const Instruction instruction = builder.emit(info, operands);
        for (const Value value : function->results(instruction))
        {
            values.push_back(value);
            if (random.flip())
            {
                function->setName(value, random.flip() ? "value" : "x.y");
            }
        }
        return true;
    }

    Symbol observer;
    std::vector<Value> values;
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
