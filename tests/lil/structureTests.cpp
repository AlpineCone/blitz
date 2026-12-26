#include "blitz/lil/builder.hpp"
#include "blitz/lil/controlFlow.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/module.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

struct Fixture
{
    explicit Fixture(const Signature& signature = {})
        : function(module.addFunction("f", signature, Linkage::Export)),
          builder(function, function.addEntry())
    {}

    Module module{*Target::parse("x86_64-linux-gnu")};
    Function& function;
    Builder builder;
};

const TestCase Constants("LIL: equal constants are one value", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Type i32 = Type::integer(32);
    const Type vector = Type::vector(i32, 2);
    test.expect(function.intConstant(i32, 5) == function.intConstant(i32, 5));
    test.expect(function.intConstant(i32, 5) != function.intConstant(Type::integer(64), 5));
    test.expect(function.intConstant(vector, 5) ==
                function.vectorConstant(vector, std::array{function.intConstant(i32, 5),
                                                           function.intConstant(i32, 5)}));
    test.expect(function.splatConstant(vector, function.poison(i32)) == function.poison(vector));
    const Type f64 = Type::floatingPoint(FloatKind::F64);
    test.expect(function.floatConstant(f64, 0.0) != function.floatConstant(f64, -0.0));
    const Value wide = function.intConstant(Type::integer(1000), -3);
    test.expect(function.constantBits(wide) == WideInt::fromSigned(1000, -3));
    // Many constants force the lookup table to grow.
    std::vector<Value> values;
    values.reserve(1000);
    for (int number = 0; number < 1000; ++number)
    {
        values.push_back(function.intConstant(i32, number));
    }
    for (int number = 0; number < 1000; ++number)
    {
        test.expect(function.intConstant(i32, number) == values[static_cast<std::size_t>(number)]);
    }
});

const TestCase Editing("LIL: instructions can move, float and disappear", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Block block = function.entry();
    const Value one = function.intConstant(Type::integer(32), 1);
    const Value a = fixture.builder.add(one, one);
    const Value b = fixture.builder.add(a, one);
    const Value c = fixture.builder.add(b, one);
    const auto order = [&]
    {
        std::vector<Instruction> list;
        std::ranges::copy(function.instructions(block), std::back_inserter(list));
        return list;
    };
    const Instruction first = function.definition(a);
    const Instruction second = function.definition(b);
    const Instruction third = function.definition(c);
    test.expect(order() == std::vector{first, second, third});
    function.detach(second);
    test.expect(function.isFloating(second) && function.hasFloating());
    test.expect(order() == std::vector{first, third});
    function.insertBefore(first, second);
    test.expect(order() == std::vector{second, first, third} && !function.hasFloating());
    function.erase(second);
    function.setOperand(third, 0, a);
    test.expect(order() == std::vector{first, third});
    test.expect(function.operands(third)[0] == a);
    // Removing the current instruction while walking is allowed.
    for (const Instruction instruction : function.instructions(block))
    {
        function.erase(instruction);
    }
    test.expect(order().empty() && !function.hasFloating());
    test.expect(!function.terminator(block).isValid());
});

const TestCase BlockOrder("LIL: blocks can move and disappear", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Block entry = function.entry();
    const Block a = function.addBlock();
    const Block b = function.addBlock();
    const Block c = function.addBlock();
    const auto order = [&]
    {
        std::vector<Block> list;
        std::ranges::copy(function.blocks(), std::back_inserter(list));
        return list;
    };
    function.moveBlock(c, a);
    test.expect(order() == std::vector{entry, c, a, b});
    function.moveBlock(c, a);
    function.moveBlock(c, c);
    test.expect(order() == std::vector{entry, c, a, b});
    function.removeBlock(b);
    test.expect(order() == std::vector{entry, c, a});
    const Block d = function.addBlock();
    function.removeBlock(a);
    test.expect(order() == std::vector{entry, c, d});
});

const TestCase Names("LIL: names stay unique and printable", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Value one = function.intConstant(Type::integer(32), 1);
    const Value a = fixture.builder.add(one, one);
    const Value b = fixture.builder.add(one, one);
    const Value c = fixture.builder.add(one, one);
    function.setName(a, "x");
    function.setName(b, "x");
    function.setName(c, "not a name");
    test.expectEqual(function.name(a), "x");
    test.expectEqual(function.name(b), "x.1");
    test.expectEqual(function.name(c), "");
    test.expectEqual(print(function, function.definition(c)), "%0 = add.i32 1, 1");
});

const TestCase CallsAndTargets("LIL: the builder makes calls and branches", [](Test& test)
{
    const Type i32 = Type::integer(32);
    Fixture fixture({.parameters = {{.type = i32}}, .results = {i32}});
    Function& function = fixture.function;
    Builder& builder = fixture.builder;
    const Symbol other = fixture.module
                             .addFunction("other",
                                          {.parameters = {{.type = i32},
                                                          {.type = i32},
                                                          {.type = i32},
                                                          {.type = i32},
                                                          {.type = i32}},
                                           .results = {i32}},
                                          Linkage::Export)
                             .symbol();
    const Value x = function.parameters()[0];
    const Value result = builder.call(other, std::array{x, x, x, x, x})[0];
    const Block next = function.addBlock();
    const Block stop = function.addBlock();
    const Value parameter = function.addParameter(next, i32);
    const std::array arguments{result};
    builder.branch(builder.compare(IntPredicate::LessS, result, x),
                   {.block = next, .arguments = arguments, .weight = 3}, {.block = stop});
    builder.setBlock(stop);
    builder.trap(TrapReason::Bounds);
    builder.setBlock(next);
    builder.ret({builder.negate(parameter)});
    Diagnostics diagnostics;
    test.expect(verify(fixture.module, diagnostics));
    test.expectEqual(print(function), "export fn @f(i32 %0) -> i32 {\n"
                                      ".1:\n"
                                      "    %1 = call @other(%0, %0, %0, %0, %0)\n"
                                      "    %2 = cmp.lt.s.i32 %1, %0\n"
                                      "    br %2, .2(%1) weight 3, .3\n"
                                      ".2(i32 %3):\n"
                                      "    %4 = sub.i32 0, %3\n"
                                      "    ret %4\n"
                                      ".3:\n"
                                      "    trap bounds\n"
                                      "}\n");

    // The host program can stand in for functions that the module does not define.
    Interpreter interpreter(fixture.module);
    interpreter.provide("other", [](Interpreter&, std::span<const RuntimeValue> list)
    {
        const WideInt sum = list[0].scalar().bits - WideInt(32, list.size());
        return HostResult{.values = {RuntimeValue::integer(sum)}};
    });
    const std::array input{RuntimeValue::integer(32, 3)};
    const Outcome outcome = interpreter.call(function.symbol(), input);
    test.expect(outcome.kind == OutcomeKind::Returned);
    test.expectEqual(outcome.values[0].toString(), "i32 2");
});

const TestCase Copies("LIL: a copied function is independent", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Value one = function.intConstant(Type::integer(32), 1);
    const Value a = fixture.builder.add(one, one);
    fixture.builder.ret();
    const std::string before = print(function);
    Function copy = function;
    copy.setOperand(copy.definition(a), 0, copy.intConstant(Type::integer(32), 7));
    test.expectEqual(print(function), before);
    test.expect(print(copy) != before);
});

// Whether every path from the entry to `inner` passes `outer`, found by searching without it.
bool dominatesSlowly(const Function& function, Block outer, Block inner)
{
    std::vector<bool> seen(function.blockCapacity());
    std::vector<Block> open;
    const auto visit = [&](Block block)
    {
        if (block != outer && !seen[block.index()])
        {
            seen[block.index()] = true;
            open.push_back(block);
        }
    };
    visit(function.entry());
    while (!open.empty())
    {
        const Block block = open.back();
        open.pop_back();
        forEachSuccessor(function, block, visit);
    }
    return !seen[inner.index()];
}

const TestCase Dominators("LIL: dominators match a plain search", [](Test& test)
{
    Random random(7);
    for (int round = 0; round < 200; ++round)
    {
        Fixture fixture;
        Function& function = fixture.function;
        std::vector<Block> blocks{function.entry()};
        const std::size_t count = 2 + random.below(12);
        while (blocks.size() < count)
        {
            blocks.push_back(function.addBlock());
        }
        const auto target = [&] { return blocks[1 + random.below(count - 1)]; };
        for (const Block block : blocks)
        {
            fixture.builder.setBlock(block);
            const std::uint64_t choice = random.below(5);
            if (choice == 0 && block != function.entry())
            {
                fixture.builder.ret();
            }
            else if (choice < 3)
            {
                fixture.builder.jump(target());
            }
            else
            {
                fixture.builder.branch(function.intConstant(Type::boolean(), 1),
                                       {.block = target()}, {.block = target()});
            }
        }
        const ControlFlow flow(function);
        test.expect(flow.reversePostorder()[0] == function.entry());
        for (const Block inner : blocks)
        {
            const bool isReachable = !dominatesSlowly(function, Block(), inner);
            if (!test.expect(isReachable == flow.isReachable(inner)) || !isReachable)
            {
                continue;
            }
            std::size_t edges = 0;
            Block closest;
            for (const Block outer : blocks)
            {
                if (!flow.isReachable(outer))
                {
                    continue;
                }
                forEachSuccessor(function, outer, [&](Block block) { edges += block == inner; });
                const bool isDominated = dominatesSlowly(function, outer, inner);
                test.expect(flow.dominates(outer, inner) == isDominated);
                // The closest dominator is the one that all others dominate.
                if (isDominated && outer != inner &&
                    (!closest.isValid() || dominatesSlowly(function, closest, outer)))
                {
                    closest = outer;
                }
            }
            test.expect(flow.immediateDominator(inner) == closest);
            test.expectEqual(flow.predecessors(inner).size(), edges);
        }
    }
});

const TestCase Limits("LIL: the interpreter stops at its limits", [](Test& test)
{
    Fixture fixture;
    Function& function = fixture.function;
    const Block loop = function.addBlock();
    fixture.builder.jump(loop);
    fixture.builder.setBlock(loop);
    fixture.builder.jump(loop);
    Interpreter interpreter(fixture.module, {.stepLimit = 1000});
    test.expect(interpreter.call(function.symbol(), {}).kind == OutcomeKind::LimitReached);

    Interpreter small(fixture.module, {.memoryLimit = 10'000});
    test.expect(small.memory().allocate(5000, 16, "a").has_value());
    test.expect(!small.memory().allocate(6000, 16, "b").has_value());
});

const TestCase HostMemory("LIL: the host program can use the memory", [](Test& test)
{
    Memory memory(DataLayout(*Target::parse("x86_64-linux-gnu")), 1 << 20);
    const Scalar block = *memory.allocate(8, 8, "block");
    test.expect(!memory.readBytes(block, 1).has_value(), "nothing was written yet");
    const std::array<std::uint8_t, 4> bytes{1, 2, 3, 4};
    test.expect(memory.writeBytes(block, bytes).has_value());
    test.expect(memory.readBytes(block, 4) == std::vector<std::uint8_t>{1, 2, 3, 4});
    test.expect(memory.load(Type::integer(32), block, 4)->scalar().bits == WideInt(32, 0x04030201));
    test.expect(memory.free(block).has_value());
    test.expect(!memory.free(block).has_value(), "freeing twice");
    test.expect(!memory.readBytes(block, 1).has_value(), "reading freed memory");

    const Scalar slot = *memory.allocate(8, 8, "slot", Region::Stack);
    test.expect(!memory.free(slot).has_value(), "freeing stack memory");
    memory.setLive(slot, false);
    memory.release(slot);
    test.expect(!memory.readBytes(slot, 1).has_value(), "reading released memory");
});

const TestCase SlotRelease("LIL: calls give back all of their stack memory", [](Test& test)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("slots.lil", R"(target "x86_64-linux-gnu"

fn @callee() {
slot %a 64 align 8
slot %b 64 align 8
entry:
    lifetime.end %a
    %c = stack.alloc 64
    ret
}

export fn @main() -> i32 {
entry:
    br loop(0)
loop(i32 %count):
    call @callee()
    %next = add.i32 %count, 1
    %more = cmp.lt.u.i32 %next, 100
    br %more, loop(%next), done
done:
    ret %next
}
)");
    Diagnostics diagnostics;
    const std::unique_ptr<Module> module = parse(sources, file, diagnostics);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        test.expect(false, formatDiagnostic(diagnostic, sources));
    }
    if (module == nullptr)
    {
        return;
    }
    // Room for a few calls at once, but not for 100.
    Interpreter interpreter(*module, {.memoryLimit = 10'000});
    const Outcome outcome = interpreter.call(module->find("main"), {});
    test.expect(outcome.kind == OutcomeKind::Returned, outcome.message);
});

} // namespace
} // namespace blitz::testing
