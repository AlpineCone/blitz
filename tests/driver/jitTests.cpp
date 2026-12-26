// Runs code in the memory of this process.

#include "blitz/driver/jit.hpp"
#include "blitz/hil/builder.hpp"
#include "blitz/hil/text.hpp"
#include "support/test.hpp"

#include <array>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

// The code generators do not support every machine yet.
#if defined(__x86_64__) && defined(__linux__)

bool add(Jit& jit, std::string_view text, std::string& errors)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("test.hil", std::string(text));
    Diagnostics diagnostics;
    const auto module = hil::parse(sources, file, Target::host(), diagnostics);
    const bool isReady = module != nullptr && jit.add(*module, diagnostics);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        errors += formatDiagnostic(diagnostic, sources);
    }
    return isReady;
}

std::int32_t CallbackSum = 0;

void callback(std::int32_t number)
{
    CallbackSum += number;
}

const TestCase Calls("JIT: calls in both directions", [](Test& test)
{
    Jit jit;
    jit.define("callback", &callback);
    jit.define("callbackSum", static_cast<const void*>(&CallbackSum));
    std::string errors;
    const bool isReady = add(jit, R"(
struct Point { i32 x; f64 y; }
extern "C" void callback(i32 number);
extern "C" i32 callbackSum;
extern "C" usize strlen(*const u8 text);
extern "C" i32 snprintf(*u8 to, usize size, *const u8 format, ...);

const [4]i32 table = {1, 10, 100, 1000};
i32 counter = 5;
[1000]u64 zeros;

i32 internal(i32 x) { return x * table[x as usize % 4]; }

export i32 count(i32 x) { counter += internal(x); return counter; }
export f64 useStruct(Point p) { return p.x as f64 * p.y; }
export void callBack() { for (i32 i in 0..4) { callback(table[i]); } }
export i32 readSum() { return callbackSum; }
export usize length(*const u8 text) { return strlen(text) + zeros[999] as usize; }
export i32 format(*u8 to, i32 number) { return snprintf(to, 20, "<%d>", number); }
export *i32 counterAddress() { return &counter; }
)",
                             errors);
    test.expectEqual(errors, std::string());
    if (!test.expect(isReady))
    {
        return;
    }
    auto* const count = jit.function<std::int32_t(std::int32_t)>("count");
    test.expectEqual(count(2), 205);
    test.expectEqual(count(1), 215);
    test.expectEqual(*jit.function<std::int32_t*()>("counterAddress")(), 215);

    struct Point
    {
        std::int32_t x;
        double y;
    };

    test.expect(jit.function<double(Point)>("useStruct")({.x = 4, .y = 2.5}) == 10);
    CallbackSum = 0;
    jit.function<void()>("callBack")();
    test.expectEqual(CallbackSum, 1111);
    test.expectEqual(jit.function<std::int32_t()>("readSum")(), 1111);
    test.expectEqual(jit.function<std::size_t(const char*)>("length")("hello"), std::size_t{5});
    std::array<char, 20> text = {};
    test.expectEqual(jit.function<int(char*, int)>("format")(text.data(), -42), 5);
    test.expectEqual(std::string_view(text.data()), std::string_view("<-42>"));
    test.expect(jit.find("internal") == nullptr && jit.find("nothing") == nullptr);

    // Later modules can use what the earlier ones export.
    test.expect(add(jit,
                    "extern \"C\" i32 count(i32 x);\nexport i32 again() { return count(0) * 2; }",
                    errors));
    test.expectEqual(jit.function<std::int32_t()>("again")(), 430);
});

const TestCase Built("JIT: runs what a frontend builds", [](Test& test)
{
    hil::Module module(Target::host());
    Diagnostics diagnostics;
    hil::ModuleBuilder build(module, diagnostics);
    const Type i64 = build.types.i64;
    const hil::Symbol power = build.function("power", i64, {{"base", i64}, {"exponent", i64}},
                                             {.linkage = hil::Linkage::Export});
    build.define(power, [&](hil::CodeBuilder& code)
    {
        const hil::Value result = code.variable("result", i64, 1);
        code.forRange(i64, 0, code.parameter(1), [&](hil::Value) { result *= code.parameter(0); });
        code.ret(result);
    });
    Jit jit;
    if (test.expect(jit.add(module, diagnostics)))
    {
        auto* const function = jit.function<std::int64_t(std::int64_t, std::int64_t)>("power");
        test.expectEqual(function(3, 13), std::int64_t{1594323});
        test.expectEqual(function(-2, 63), std::numeric_limits<std::int64_t>::min());
    }
});

const TestCase Mistakes("JIT: explains what is wrong", [](Test& test)
{
    const auto expect =
        [&](std::string_view text, std::string_view message, const JitOptions& options = {})
    {
        Jit jit(options);
        std::string errors;
        test.expect(!add(jit, text, errors));
        test.expect(errors.contains(message), std::format("got `{}`", errors));
    };
    expect("extern \"C\" void missing_1();\nexport void f() { missing_1(); }",
           "nothing defines `missing_1`");
    expect("extern \"C\" i32 putchar(i32 c);\nexport void f() { putchar(65); }",
           "nothing defines `putchar`", {.canUseProcess = false});
    expect("threadlocal i32 x;\nexport i32 f() { return x; }",
           "thread-local variables do not work in memory yet");
    expect("export i32 f() { }", "`f` can end without returning a value");
});

const TestCase Helpers("JIT: each module can need the same helper functions", [](Test& test)
{
    Jit jit;
    std::string errors;
    test.expect(add(jit, R"(
export i32 first(i64 number) { return @truncate(i32, (number as i128 << 70) / (1 << 68)); }
)",
                    errors));
    test.expect(add(jit, R"(
export i32 second(i64 number) { return @truncate(i32, (number as i128 << 70) / (1 << 69)); }
)",
                    errors));
    if (test.expectEqual(errors, std::string()))
    {
        test.expectEqual(jit.function<std::int32_t(std::int64_t)>("first")(5), 20);
        test.expectEqual(jit.function<std::int32_t(std::int64_t)>("second")(-5), -10);
    }
});

#endif

const TestCase OtherMachine("JIT: refuses code for another machine", [](Test& test)
{
    const bool isArm = Target::host().arch == Arch::AArch64;
    const hil::Module module(*Target::parse(isArm ? "x86_64-linux-gnu" : "aarch64-linux"));
    Diagnostics diagnostics;
    Jit jit;
    test.expect(!jit.add(module, diagnostics));
    const std::vector<Diagnostic> messages = diagnostics.take();
    test.expect(messages.size() == 1 && messages[0].message.starts_with("this module is for "));
});

} // namespace
} // namespace blitz::testing
