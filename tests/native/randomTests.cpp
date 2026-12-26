// Builds random programs and compares their native code with the interpreter.

#include "blitz/lil/builder.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "native/nativeProgram.hpp"
#include "support/randomOperations.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

class ProgramGenerator : public OperationGenerator
{
public:
    explicit ProgramGenerator(std::uint64_t seed)
        : OperationGenerator(seed, true), module(*Target::parse("x86_64-linux-gnu"))
    {
        std::vector<std::uint8_t> bytes(slotSize);
        for (std::uint8_t& byte : bytes)
        {
            byte = static_cast<std::uint8_t>(random.next());
        }
        global = module.addGlobal("shared", {.bytes = std::move(bytes)});
        module.info(global).alignment = 16;
    }

    void run()
    {
        usesAllTypes = random.flip();
        // Small programs make it easier to see what went wrong.
        listSize = 1 + random.below(6);
        const std::uint64_t count = 1 + random.below(4);
        for (std::uint64_t index = 0; index < count; ++index)
        {
            addFunction(index);
        }
        std::vector<TestCall> calls;
        for (const Symbol symbol : functions)
        {
            for (int repeat = 0; repeat < 2; ++repeat)
            {
                TestCall call{.function = symbol};
                const Signature& signature = module.function(symbol)->signature();
                for (std::size_t index = 0; index < signature.parameters.size(); ++index)
                {
                    call.arguments.push_back(random.flip() ? random.below(5) : random.next());
                }
                calls.push_back(std::move(call));
            }
        }
        addMain(module, calls);
    }

    Module module;

private:
    static constexpr std::uint64_t slotSize = 64;

    std::vector<Type> anyTypes(std::uint64_t limit)
    {
        std::vector<Type> types;
        for (std::uint64_t left = random.below(limit + 1); left != 0; --left)
        {
            types.push_back(anyType());
        }
        return types;
    }

    void addFunction(std::uint64_t index)
    {
        Signature signature;
        for (const Type type : anyTypes(12))
        {
            signature.parameters.push({.type = type});
        }
        for (const Type type : anyTypes(random.below(4) == 0 ? 8 : 3))
        {
            signature.results.push(type);
        }
        // Some functions end by calling an earlier one with the same results. It cannot need more
        // space for arguments than the function itself got.
        Symbol last = functions.empty() || random.below(3) != 0
                          ? Symbol()
                          : functions[random.below(functions.size())];
        if (last.isValid() && !std::ranges::all_of(module.function(last)->signature().parameters,
                                                   [&](const Parameter& parameter)
        { return isPlain(parameter.type); }))
        {
            last = {};
        }
        if (last.isValid())
        {
            const Signature& other = module.function(last)->signature();
            signature.results = other.results;
            if (other.parameters.size() > 6)
            {
                signature.parameters = other.parameters;
            }
            signature.convention = other.convention;
        }
        else if (random.below(4) == 0)
        {
            signature.convention = CallingConvention::Auto;
        }
        const bool isInternal = signature.convention == CallingConvention::Auto || random.flip();
        function = &module.addFunction(std::format("f{}", index), signature,
                                       isInternal ? Linkage::Internal : Linkage::Export);
        values.clear();
        inexact.clear();
        Builder builder(*function, function->addEntry());
        for (const Value parameter : function->parameters(builder.block()))
        {
            values.push_back(parameter);
            noteResult(parameter);
        }
        places = {function->address(global)};
        for (std::uint64_t slot = random.below(3); slot != 0; --slot)
        {
            const Value place = function->addSlot(slotSize, random.flip() ? 16 : 64);
            const Value byte = pick(Type::integer(8));
            builder.memory(Opcode::MemFill, place, byte, number(slotSize), 16);
            places.push_back(place);
        }
        addStatements(builder, 0);
        functions.push_back(function->symbol());
        if (last.isValid())
        {
            builder.tailCall(last, pickArguments(last));
            return;
        }
        SmallVector<Value, 4> results;
        for (const Type type : signature.results)
        {
            results.push(pick(type));
        }
        builder.ret(results);
    }

    // Whether every processor has registers for the type.
    static bool isPlain(Type type)
    {
        return !type.isVector() && (type.isInt() ? type.intWidth() <= 64
                                                 : type.floatKind() == FloatKind::F32 ||
                                                       type.floatKind() == FloatKind::F64);
    }

    Value number(std::uint64_t value)
    {
        return function->intConstant(Type::integer(64), static_cast<std::int64_t>(value));
    }

    void addStatements(Builder& builder, unsigned depth)
    {
        for (std::uint64_t left = 1 + random.below(listSize); left != 0; --left)
        {
            switch (random.below(depth < 3 ? 13 : 8))
            {
            case 0:
                addDivision(builder);
                break;
            case 1:
            case 2:
                addMemoryAccess(builder);
                break;
            case 3:
                addAtomic(builder);
                break;
            case 4:
                addBlockOperation(builder);
                break;
            case 7:
                addSelect(builder);
                break;
            case 8:
            case 9:
                addChoice(builder, depth);
                break;
            case 10:
                addLoop(builder, depth);
                break;
            case 11:
                addSwitch(builder, depth);
                break;
            case 12:
                addCall(builder);
                break;
            default:
                addOperations(builder, 1 + random.below(8));
                break;
            }
        }
    }

    // Divisions that do not trap.
    void addDivision(Builder& builder)
    {
        constexpr std::uint32_t widths[] = {3, 8, 16, 17, 32, 64, 65, 100, 128, 200, 256, 320};
        const Type type = Type::integer(widths[random.below(usesAllTypes ? 12 : 6)]);
        const bool isSigned = random.flip();
        Value left = pick(type);
        const Value one = function->intConstant(type, 1);
        const Value right = builder.bitOr(pick(type), one);
        if (isSigned)
        {
            left = builder.binary(Opcode::ShrU, left, one);
        }
        const Opcode opcode = isSigned ? (random.flip() ? Opcode::DivS : Opcode::RemS)
                                       : (random.flip() ? Opcode::DivU : Opcode::RemU);
        values.push_back(builder.binary(opcode, left, right));
    }

    // An address inside of some memory where `size` bytes can be accessed.
    Value anyAddress(Builder& builder, std::uint64_t size)
    {
        const Value place = places[random.below(places.size())];
        const std::uint64_t count = slotSize / size;
        if (random.flip())
        {
            return builder.pointerAdd(place, number(random.below(count) * size));
        }
        const Type word = Type::integer(64);
        const Value index = builder.bitAnd(pick(word), number(std::bit_floor(count) - 1));
        return builder.pointerAdd(place, index, size);
    }

    void addMemoryAccess(Builder& builder)
    {
        const Type type = anyType();
        const std::uint64_t size = std::bit_ceil(memoryLayout(type, module.layout()).size);
        if (size > slotSize)
        {
            return;
        }
        const std::uint64_t natural = memoryLayout(type, module.layout()).alignment;
        const std::uint64_t alignment =
            std::min({size, natural, std::uint64_t{16}}) >> (usesAllTypes ? random.below(2) : 0);
        const Value address = anyAddress(builder, size);
        const bool holdsAnyBits =
            type.holdsFloats() ? type.floatKind() != FloatKind::F80
                               : type.intWidth() >= 8 && std::has_single_bit(type.intWidth());
        if (random.flip())
        {
            builder.store(pick(type, true), address, alignment);
            values.push_back(builder.load(type, address, alignment));
        }
        else if (holdsAnyBits)
        {
            values.push_back(builder.load(type, address, alignment));
        }
    }

    void addAtomic(Builder& builder)
    {
        const Type type = anyScalar();
        if (!isPlain(type))
        {
            return;
        }
        const std::uint64_t size = accessSize(type, module.layout());
        const Value address = anyAddress(builder, std::bit_ceil(size));
        builder.atomicStore(pick(type, true), address,
                            random.flip() ? Ordering::SequentiallyConsistent : Ordering::Release);
        if (type.isFloat())
        {
            values.push_back(builder.atomicUpdate(CombineKind::Exchange, address, pick(type, true),
                                                  Ordering::AcquireRelease));
        }
        else if (random.flip())
        {
            using enum CombineKind;
            constexpr CombineKind kinds[] = {Add,  And,  Exchange, MaxS, MaxU,
                                             MinS, MinU, Or,       Sub,  Xor};
            values.push_back(builder.atomicUpdate(kinds[random.below(std::size(kinds))], address,
                                                  pick(type), Ordering::Relaxed));
        }
        else
        {
            const auto [old, isEqual] =
                builder.compareExchange(address, pick(type), pick(type),
                                        Ordering::SequentiallyConsistent, Ordering::Relaxed);
            values.push_back(old);
            values.push_back(isEqual);
        }
        values.push_back(builder.atomicLoad(type, address, Ordering::Acquire));
    }

    void addBlockOperation(Builder& builder)
    {
        const std::uint64_t half = slotSize / 2;
        const Value size = random.flip()
                               ? number(random.below(half + 1))
                               : builder.bitAnd(pick(Type::integer(64)), number(half - 1));
        const Value place = places[random.below(places.size())];
        const Value low = builder.pointerAdd(place, number(random.below(half)));
        if (random.below(3) == 0)
        {
            builder.memory(Opcode::MemFill, low, pick(Type::integer(8)), size);
        }
        else if (random.flip())
        {
            const Value from = builder.pointerAdd(place, number(random.below(half)));
            builder.memory(Opcode::MemMove, low, from, size);
        }
        else
        {
            builder.memory(Opcode::MemCopy, place, builder.pointerAdd(place, number(half)),
                           builder.binary(Opcode::MinU, size, number(half)));
        }
    }

    // Runs the code of a block that not every path reaches.
    template <typename Body>
    void inBlock(Builder& builder, Block block, const Body& body)
    {
        const std::size_t count = values.size();
        builder.setBlock(block);
        body();
        values.resize(count);
    }

    // Makes a block that receives a few values.
    Block addJoin(std::vector<Type>& types)
    {
        const Block join = function->addBlock();
        types = anyTypes(5);
        for (const Type type : types)
        {
            noteResult(function->addParameter(join, type));
        }
        return join;
    }

    SmallVector<Value, 8> pickAll(const std::vector<Type>& types)
    {
        SmallVector<Value, 8> picked;
        for (const Type type : types)
        {
            picked.push(pick(type));
        }
        return picked;
    }

    void continueIn(Builder& builder, Block block)
    {
        builder.setBlock(block);
        for (const Value parameter : function->parameters(block))
        {
            values.push_back(parameter);
        }
    }

    // Often a comparison that nothing else uses.
    Value anyCondition(Builder& builder)
    {
        if (random.below(3) == 0)
        {
            return pick(Type::boolean());
        }
        const Type type = anyScalar();
        if (type.isFloat())
        {
            const auto predicate = static_cast<FloatPredicate>(random.below(14));
            return builder.compare(predicate, pick(type), pick(type));
        }
        return builder.compare(static_cast<IntPredicate>(random.below(10)), pick(type), pick(type));
    }

    void addSelect(Builder& builder)
    {
        const Type type = anyType();
        const Value yes = pick(type);
        const Value no = pick(type);
        const Value result = builder.select(anyCondition(builder), yes, no);
        values.push_back(result);
        noteResult(result);
    }

    void addChoice(Builder& builder, unsigned depth)
    {
        std::vector<Type> types;
        const Block join = addJoin(types);
        const Value condition = anyCondition(builder);
        // Both ways may lead straight to the join.
        const Block left = random.flip() ? function->addBlock() : join;
        const Block right = random.flip() ? function->addBlock() : join;
        const auto toLeft = left == join ? pickAll(types) : SmallVector<Value, 8>();
        const auto toRight = right == join ? pickAll(types) : SmallVector<Value, 8>();
        builder.branch(condition, {.block = left, .arguments = toLeft},
                       {.block = right, .arguments = toRight});
        for (const Block block : {left, right})
        {
            if (block != join)
            {
                inBlock(builder, block, [&]
                {
                    addStatements(builder, depth + 1);
                    builder.jump(join, pickAll(types));
                });
            }
        }
        continueIn(builder, join);
    }

    void addLoop(Builder& builder, unsigned depth)
    {
        const Type counter = Type::integer(random.flip() ? 32 : 8);
        std::vector<Type> types;
        const Block body = addJoin(types);
        // The loop itself has the counter as one more parameter.
        types.insert(types.begin(), counter);
        const Block loop = function->addBlock();
        const Block after = function->addBlock();
        for (const Type type : types)
        {
            noteResult(function->addParameter(loop, type));
        }
        SmallVector<Value, 8> start = pickAll(types);
        start[0] = function->intConstant(counter, 0);
        builder.jump(loop, start);
        const std::size_t count = values.size();
        continueIn(builder, loop);
        const Value index = function->parameters(loop)[0];
        const bool testsFirst = random.flip();
        const Value limit =
            function->intConstant(counter, static_cast<std::int64_t>(1 + random.below(4)));
        if (testsFirst)
        {
            const auto passed = pickAll({types.begin() + 1, types.end()});
            builder.branch(builder.compare(IntPredicate::LessU, index, limit),
                           {.block = body, .arguments = passed}, {.block = after});
        }
        else
        {
            builder.jump(body, pickAll({types.begin() + 1, types.end()}));
        }
        const std::size_t loopCount = values.size();
        continueIn(builder, body);
        addStatements(builder, depth + 1);
        const Value next = builder.add(index, function->intConstant(counter, 1));
        SmallVector<Value, 8> again = pickAll(types);
        again[0] = next;
        if (testsFirst)
        {
            builder.jump(loop, again);
            values.resize(loopCount);
        }
        else
        {
            builder.branch(builder.compare(IntPredicate::LessU, next, limit),
                           {.block = loop, .arguments = again}, {.block = after});
        }
        // What the loop computed is still visible, since every way out passes through it.
        if (random.flip())
        {
            values.resize(count);
        }
        builder.setBlock(after);
    }

    void addSwitch(Builder& builder, unsigned depth)
    {
        constexpr std::uint32_t widths[] = {3, 8, 32, 64};
        const Type type = Type::integer(widths[random.below(std::size(widths))]);
        std::vector<Type> types;
        const Block join = addJoin(types);
        std::set<std::int64_t> cases;
        const bool isDense = random.flip();
        for (std::uint64_t left = random.below(8); left != 0; --left)
        {
            const auto low = static_cast<std::int64_t>(random.below(7)) - 3;
            cases.insert(isDense || type.intWidth() == 3
                             ? low
                             : low * (std::int64_t{1} << (type.intWidth() - 4)));
        }
        std::vector<TargetOperands> targets;
        std::vector<SmallVector<Value, 8>> arguments;
        arguments.reserve(cases.size() + 1);
        std::vector<Block> blocks;
        const auto addTarget = [&](bool isDefault, std::int64_t value)
        {
            Block block = join;
            if (random.flip())
            {
                block = function->addBlock();
                blocks.push_back(block);
                arguments.emplace_back();
            }
            else
            {
                arguments.push_back(pickAll(types));
            }
            TargetOperands target{.block = block, .arguments = arguments.back()};
            if (!isDefault)
            {
                target.caseValue = function->intConstant(type, value);
            }
            targets.push_back(target);
        };
        addTarget(true, 0);
        for (const std::int64_t value : cases)
        {
            addTarget(false, value);
        }
        Value chosen = pick(type);
        if (random.flip())
        {
            chosen = builder.bitAnd(chosen, function->intConstant(type, 7));
        }
        builder.switchOn(chosen, targets);
        for (const Block block : blocks)
        {
            inBlock(builder, block, [&]
            {
                if (random.flip())
                {
                    addStatements(builder, depth + 1);
                }
                builder.jump(join, pickAll(types));
            });
        }
        continueIn(builder, join);
    }

    SmallVector<Value, 8> pickArguments(Symbol callee)
    {
        SmallVector<Value, 8> arguments;
        for (const Parameter& parameter : module.function(callee)->signature().parameters)
        {
            arguments.push(pick(parameter.type));
        }
        return arguments;
    }

    void addCall(Builder& builder)
    {
        if (functions.empty())
        {
            return;
        }
        const Symbol callee = functions[random.below(functions.size())];
        const Signature& signature = module.function(callee)->signature();
        const auto arguments = pickArguments(callee);
        const ValueRange results =
            signature.convention == CallingConvention::Auto || random.flip()
                ? builder.call(callee, arguments)
                : builder.callIndirect(function->address(callee), signature, arguments);
        for (const Value result : results)
        {
            values.push_back(result);
            noteResult(result);
        }
    }

    std::uint64_t listSize = 1; // Of each list of statements.
    Symbol global;
    std::vector<Symbol> functions;
    std::vector<Value> places; // Memory that the function in progress may use.
};

// Checks one program and returns what is wrong with it.
std::string check(std::uint64_t seed, const Module& module,
                  const std::optional<CpuFeatures>& features)
{
    Diagnostics diagnostics;
    if (!verify(module, diagnostics))
    {
        return diagnostics.take().at(0).message;
    }
    const auto executable = buildExecutable(module, diagnostics, {.features = features});
    if (!executable)
    {
        return diagnostics.take().at(0).message;
    }
    if (!CanRunNative)
    {
        return {};
    }
    const RunResult expected = interpret(module);
    const RunResult result = runNative(*executable);
    if (result == expected)
    {
        return {};
    }
    const std::string path =
        (std::filesystem::temp_directory_path() / std::format("blitzSeed{}.lil", seed)).string();
    std::ofstream(path) << print(module);
    std::size_t place = 0;
    while (place < std::min(expected.output.size(), result.output.size()) &&
           result.output[place] == expected.output[place])
    {
        ++place;
    }
    return std::format("`{}` instead of `{}`, result {} of {}. The program is in {}", result.end,
                       expected.end, place / 8, expected.output.size() / 8, path);
}

const TestCase RandomPrograms("Native: random programs do the same as in the interpreter",
                              [](Test& test)
{
    constexpr std::uint64_t rounds = 1000;
    for (std::uint64_t seed = 0; seed < rounds; ++seed)
    {
        ProgramGenerator generator(seed);
        generator.run();
        for (const std::optional<CpuFeatures>& features : testedFeatures())
        {
            test.expectEqual(check(seed, generator.module, features), std::string(),
                             std::format("seed {}{}", seed, features ? ", all features" : ""));
        }
    }
});

} // namespace
} // namespace blitz::testing
