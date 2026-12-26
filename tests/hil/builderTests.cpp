#include "blitz/hil/builder.hpp"
#include "blitz/hil/lower.hpp"
#include "blitz/hil/text.hpp"
#include "blitz/hil/verifier.hpp"
#include "blitz/lil/interpreter.hpp"
#include "blitz/lil/verifier.hpp"
#include "support/expectations.hpp"
#include "support/test.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace blitz::testing
{
namespace
{

using namespace hil;

// A module that is built, checked and run.
struct Program
{
    Diagnostics diagnostics;
    Module module{*Target::parse("x86_64-linux-gnu")};
    ModuleBuilder build{module, diagnostics};
    const Types& types = build.types;

    // All messages as one text.
    std::string errors()
    {
        verify(module, diagnostics);
        std::string text;
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            text += diagnostic.message + "\n";
        }
        return text;
    }

    // Calls a function without parameters.
    std::string run(Test& test, std::string_view name)
    {
        if (!test.expectEqual(errors(), std::string(), "building"))
        {
            return {};
        }
        // The text form has to describe the same program.
        SourceManager sources;
        const SourceFile file = sources.addFile("printed.hil", print(module));
        const auto again = parse(sources, file, module.target, diagnostics);
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            test.expect(false, formatDiagnostic(diagnostic, sources));
        }
        const auto lowered = lower(module, diagnostics);
        if (!test.expect(lowered != nullptr) || !test.expect(again != nullptr))
        {
            return {};
        }
        test.expect(lil::verify(*lowered, diagnostics));
        test.expectEqual(print(*again), print(module), "printing");
        lil::Interpreter interpreter(*lowered);
        return describeOutcome(interpreter.call(lowered->find(name), {}));
    }
};

// The message for a function `f` with the content.
std::string messageFor(const std::function<void(CodeBuilder&, const Types&)>& content)
{
    Program program;
    const Types& types = program.types;
    const Type point = types.structure("Point", {{"x", types.i32}, {"y", types.i32}});
    const Symbol f = program.build.function(
        "f", types.i32,
        {{"x", types.i32}, {"p", types.nullable(types.i32)}, {"point", types.pointer(point)}});
    program.build.define(f, [&](CodeBuilder& code) { content(code, types); });
    return program.errors();
}

const TestCase Sample("Builder: sums the elements of an array", [](Test& test)
{
    Program program;
    ModuleBuilder& build = program.build;
    const Types& types = program.types;
    const Symbol sum = build.function("sum", types.i64, {{"data", types.constSlice(types.i32)}},
                                      {.linkage = Linkage::Export});
    build.define(sum, [&](CodeBuilder& code)
    {
        const Value total = code.variable("total", types.i64, 0);
        code.forEach(code.parameter(0), [&](Value value) { total += value.as(types.i64); });
        code.ret(total);
    });
    const Symbol numbers = build.global("numbers", types.array(4, types.i32), {.isConst = true});
    build.initialize(numbers, [&](CodeBuilder& code)
    { return code.make(types.array(4, types.i32), {1, 2, 3, -10}); });
    const Symbol start = build.function("start", types.i64, {}, {.linkage = Linkage::Export});
    build.define(start, [&](CodeBuilder& code)
    { code.ret(code.call(sum, {code.value(numbers).address()})); });
    test.expectEqual(program.run(test, "start"), std::string("i64 -4"));
    test.expect(print(program.module).contains("total += value as i64;"), print(program.module));
});

const TestCase Statements("Builder: every statement", [](Test& test)
{
    Program program;
    ModuleBuilder& build = program.build;
    const Types& types = program.types;
    const Symbol start = build.function("start", types.i32, {}, {.linkage = Linkage::Export});
    build.define(start, [&](CodeBuilder& code)
    {
        const Value trace = code.variable("trace", types.i32, 0);
        const auto note = [&](int digit) { trace.set(trace * 10 + digit); };
        code.block([&]
        {
            code.defer([&] { note(2); });
            note(1);
        });
        const Value i = code.variable("i", types.i32, 0);
        code.whileLoop(i < 5, [&]
        {
            i += 1;
            code.ifThen(i == 2, [&] { code.continueLoop(); });
            code.ifThen(i == 4, [&] { code.breakLoop(); }, [&] { trace += i; });
        });
        code.forLoop(i > 0, [&] { i -= 2; }, [&] { trace += 100; });
        code.forRange(types.i32, 0, 5, [&](Value index)
        {
            const Loop outer = code.currentLoop();
            code.loop([&]
            {
                code.ifThen(index == 3, [&] { code.breakLoop(outer); });
                code.breakLoop();
            });
            trace += 1;
        });
        code.switchOn(trace % 5, [&](SwitchBuilder& cases)
        {
            cases.on({4, Label(0, 2)}, [&]
            {
                trace += 1000;
                cases.fallthrough();
            });
            cases.on({3}, [&] { trace += 2000; });
            cases.otherwise([&] { trace += 4000; });
        });
        // 12, + 1 + 3 = 16, + 200 = 216, + 3 = 219, + 3000
        code.ret(trace);
    });
    test.expectEqual(program.run(test, "start"), std::string("i32 3219"));
});

const TestCase Expressions("Builder: values of every sort", [](Test& test)
{
    Program program;
    ModuleBuilder& build = program.build;
    const Types& types = program.types;
    const Type point = types.structure("Point", {{"x", types.i32}, {"y", types.i32}});
    const Type shape = types.variant("Shape", {{"circle", types.f64},
                                               {"box", types.tuple({types.i32, types.i32})},
                                               {"empty", types.nothing}});
    const Type problem = types.errorSet("Problem", {"Small", "Large"});
    const Type color = types.enumeration("Color", types.u8, {{"red", 1}, {"blue", 5}});
    const Type list = types.declareStructure("List");
    types.defineStructure(list, {{"value", types.i32}, {"next", types.nullable(list)}});

    const Symbol check =
        build.function("check", types.errorResult(problem, types.i32), {{"number", types.i32}});
    build.define(check, [&](CodeBuilder& code)
    {
        const Value number = code.parameter(0);
        code.ifThen(number < 0, [&] { code.ret(code.caseOf(problem, "Small")); });
        code.ret(code.select(number > 100, code.caseOf(problem, "Large"), number));
    });
    const Symbol twice =
        build.function("twice", types.errorResult(problem, types.i32), {{"number", types.i32}});
    build.define(twice, [&](CodeBuilder& code)
    { code.ret(code.tryValue(code.call(check, {code.parameter(0)})) * 2); });

    const Symbol start = build.function("start", types.boolean, {}, {.linkage = Linkage::Export});
    build.define(start, [&](CodeBuilder& code)
    {
        const auto require = [&](const Operand& condition)
        { code.ifThen(!code.value(condition), [&] { code.ret(false); }); };
        const Value p = code.variable("p", point, code.make(point, {3, 4}));
        const Value x = p.member("x");
        x *= 5;
        x += p.member("y");
        require(x == 19 && p.member("y") != 5);
        const Value pointer = code.let("pointer", p.address());
        pointer.member("y").set(-7);
        require((*pointer).member("y") == -7);

        const Value seven = code.let(p.member("x") - 12);
        require(1 + seven * 2 - 5 == 10 && (seven << 2) == 28 && (seven >> 1) == 3);
        require((seven & 3) == 3 && (seven | 8) == 15 && (seven ^ 1) == 6 && ~seven == -8);
        require(seven / 2 == 3 && seven % 4 == 3 && -seven < 0 && seven <= 7 && seven >= 7);
        require(seven.as(types.f64) / 2 == 3.5 && seven.as(types.u8) == 7);
        require(code.value(0x1234, types.i32).truncate(types.u8) == 0x34);
        require(code.value(~std::uint64_t{0}, types.u64).bitCast(types.i64) == -1);
        require(code.builtin(BuiltinKind::PopCount, {seven}) == 3);
        require(code.rule(RuleKind::Saturating, code.value(250, types.u8) + 10) == 255);

        const Value array =
            code.variable("array", types.array(3, types.i32), code.zero(types.array(3, types.i32)));
        code.forRange(types.usize, 0, 3,
                      [&](Value index) { array[index].set(index.as(types.i32) * 3); });
        const Value slice = code.let("slice", array.slice(1, 3));
        require(slice.member("len") == 2 && slice[1] == 6 && slice.sliceFrom(1)[0] == 6);
        code.forEach(slice, [&](Value value, Value index)
        { require(value == (index.as(types.i32) + 1) * 3); });

        const Value area = code.variable("area", types.i32, 0);
        const Value box = code.variable("box", shape, code.caseOf(shape, "box", {4, 5}));
        code.match(box, [&](MatchBuilder& cases)
        {
            cases.on("box", [&](std::span<const Value> sides) { area.set(sides[0] * sides[1]); });
            cases.on("circle", [&](std::span<const Value>) { code.trap(); });
            cases.otherwise([&] { code.ret(false); });
        });
        code.ifCase(box, "box", [&](std::span<const Value> sides) { area += sides[0]; });
        code.ifCase(box, "empty", [&](std::span<const Value>) { area += 100; }, [&] { area += 1; });
        require(area == 25);

        const Value last = code.variable("last", list, code.make(list, {2, nullptr}));
        const Value first = code.variable("first", list, code.make(list, {1, last.address()}));
        code.ifNotNull(first.member("next"), [&](Value next) { area += next.member("value"); });
        code.ifNotNull(last.member("next"), [&](Value) { area += 100; }, [&] { area += 3; });
        require(area == 30 && last.member("next") == nullptr);

        require(code.catchError(code.call(twice, {50}), 0) == 100);
        require(code.catchError(code.call(twice, {500}), 7) == 7);
        const Value caught = code.let(code.catchError(code.call(check, {5}), [&](Value error)
        {
            require(error == code.caseOf(problem, "Large"));
            code.trap();
        }));
        require(caught == 5);
        require(code.caseOf(color, "blue").as(types.i32) == 5);
        require(code.let("text", "ab")[1] == 'b');
        const Value function = code.let("function", twice);
        require(code.catchError(code.call(function, {4}), 0) == 8);
        code.run(code.catchError(code.call(function, {4}), 0));
        code.ret(true);
    });
    test.expectEqual(program.run(test, "start"), std::string("i1 true"));
});

const TestCase Messages("Builder: mistakes give clear messages", [](Test& test)
{
    const auto expect = [&](std::string_view expected,
                            const std::function<void(CodeBuilder&, const Types&)>& content)
    { test.expectEqual(messageFor(content), std::string(expected) + "\n"); };

    expect("in `f`: expected `i32`, but this is `i64`; `as i32` converts it",
           [](CodeBuilder& code, const Types& types)
    { code.ret(code.parameter(0).as(types.i64) + 1); });
    expect("in `f`: this value is used more than once; keep it in a variable, such as with `let`",
           [](CodeBuilder& code, const Types&)
    {
        const Value sum = code.parameter(0) + 1;
        code.ret(sum * sum);
    });
    expect("in `f`: this expression or statement is never used", [](CodeBuilder& code, const Types&)
    {
        static_cast<void>(code.call(Symbol(0), {1, nullptr, code.parameter(2)}));
        code.ret(1);
    });
    expect("in `f`: `Point` has no member `z`", [](CodeBuilder& code, const Types&)
    {
        code.parameter(2).member("z") += 1;
        code.ret(1);
    });
    expect("in `f`: there is no loop here", [](CodeBuilder& code, const Types&)
    {
        code.breakLoop();
        code.ret(1);
    });
    expect("in `f`: expected a pointer", [](CodeBuilder& code, const Types&)
    {
        code.ifNotNull(code.parameter(0), [&](Value value) { code.ret(value + 1); });
        code.ret(1);
    });
    expect("in `f`: `inner` is not declared here", [](CodeBuilder& code, const Types& types)
    {
        std::vector<Value> kept;
        code.block([&] { kept.push_back(code.variable("inner", types.i32, 1)); });
        code.ret(kept[0]);
    });
    expect("in `f`: there is no parameter 5",
           [](CodeBuilder& code, const Types&) { code.ret(code.parameter(5)); });
    expect("in `f`: this match has no case for `b`", [](CodeBuilder& code, const Types& types)
    {
        const Type choice = types.variant("Choice", {{"a", types.i32}, {"b", types.nothing}});
        code.match(code.caseOf(choice, "b"), [&](MatchBuilder& cases)
        { cases.on("a", [&](std::span<const Value> parts) { code.ret(parts[0]); }); });
        code.ret(1);
    });

    Program program;
    program.build.function("twice", program.types.nothing, {});
    program.build.externFunction("twice", program.types.nothing, {});
    test.expectEqual(program.errors(),
                     std::string("`twice` has no code\nthere is another `twice` already\n"));
});

} // namespace
} // namespace blitz::testing
