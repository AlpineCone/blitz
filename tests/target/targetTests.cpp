#include "blitz/target/cpuFeatures.hpp"
#include "blitz/target/dataLayout.hpp"
#include "blitz/target/target.hpp"
#include "support/test.hpp"

#include <cstdio>
#include <format>

namespace blitz::testing
{
namespace
{

constexpr std::string_view CanonicalNames[] = {
    "x86_64-linux-gnu",    "x86_64-linux-musl",    "aarch64-linux-gnu",  "aarch64-linux-android",
    "x86_64-windows-msvc", "aarch64-windows-msvc", "x86_64-windows-gnu", "x86_64-macos",
    "aarch64-macos",       "aarch64-ios",          "riscv64-linux-gnu",  "wasm32-wasi",
    "x86_64-freebsd",      "aarch64-none",         "wasm32-none",
};

const TestCase Names("Target: names round trip", [](Test& test)
{
    for (const std::string_view name : CanonicalNames)
    {
        const Result<Target> target = Target::parse(name);
        if (test.expect(target.has_value(), name))
        {
            test.expectEqual(target->toString(), name);
        }
    }
    const Target host = Target::host();
    test.expect(Target::parse(host.toString()) == host);
});

const TestCase OtherSpellings("Target: understands gcc and clang names", [](Test& test)
{
    const auto canonical = [](std::string_view text) { return Target::parse(text)->toString(); };
    test.expectEqual(canonical("x86_64-unknown-linux-gnu"), "x86_64-linux-gnu");
    test.expectEqual(canonical("x86_64-pc-windows-msvc19.40"), "x86_64-windows-msvc");
    test.expectEqual(canonical("arm64-apple-macosx14.0"), "aarch64-macos");
    test.expectEqual(canonical("arm64-apple-ios17.2"), "aarch64-ios");
    test.expectEqual(canonical("aarch64-linux-android21"), "aarch64-linux-android");
    test.expectEqual(canonical("aarch64-none-elf"), "aarch64-none");
    test.expectEqual(canonical("x86_64-linux"), "x86_64-linux-gnu");
    test.expectEqual(canonical("wasm32-unknown-wasip1"), "wasm32-wasi");
});

const TestCase BadNames("Target: explains bad names", [](Test& test)
{
    const auto message = [](std::string_view text) { return Target::parse(text).error().message; };
    test.expectEqual(message("z80-linux"), "unknown processor 'z80' in target 'z80-linux'");
    test.expectEqual(message("x86_64"), "target 'x86_64' names no operating system");
    test.expectEqual(message("x86_64-beos"), "unknown part 'beos' in target 'x86_64-beos'");
    test.expectEqual(message("riscv64-macos"), "target 'riscv64-macos' does not exist");
    for (const std::string_view text : {"", "-", "x86_64-", "x86_64-linux-gnu-extra-more",
                                        "x86_64-macos-gnu", "wasm32-linux", "x86_64-14"})
    {
        test.expect(!Target::parse(text), text);
    }
});

const TestCase Formats("Target: picks the object format", [](Test& test)
{
    const auto format = [](std::string_view text) { return Target::parse(text)->objectFormat(); };
    test.expectEqual(format("x86_64-linux"), ObjectFormat::Elf);
    test.expectEqual(format("x86_64-windows"), ObjectFormat::Coff);
    test.expectEqual(format("aarch64-ios"), ObjectFormat::MachO);
    test.expectEqual(format("wasm32-wasi"), ObjectFormat::Wasm);
    test.expectEqual(format("aarch64-none"), ObjectFormat::Elf);
});

// The expected numbers come from clang's _BitInt on each target.
const TestCase Integers("DataLayout: stores integers like C", [](Test& test)
{
    struct Case
    {
        std::string_view target;
        std::uint32_t width;
        MemoryLayout expected;
    };

    constexpr Case cases[] = {
        {"x86_64-linux", 1, {1, 1}},     {"x86_64-linux", 9, {2, 2}},
        {"x86_64-linux", 33, {8, 8}},    {"x86_64-linux", 65, {16, 8}},
        {"x86_64-linux", 128, {16, 16}}, {"x86_64-linux", 129, {24, 8}},
        {"x86_64-linux", 200, {32, 8}},  {"aarch64-linux", 65, {16, 16}},
        {"aarch64-macos", 80, {16, 16}}, {"riscv64-linux", 80, {16, 8}},
        {"wasm32-wasi", 80, {16, 8}},    {"x86_64-windows", 80, {16, 8}},
    };
    for (const Case& item : cases)
    {
        const DataLayout data(*Target::parse(item.target));
        test.expect(data.integer(item.width) == item.expected,
                    std::format("{} on {}", item.width, item.target));
    }
});

const TestCase LongDouble("DataLayout: knows C's long double", [](Test& test)
{
    const auto kind = [](std::string_view text)
    { return DataLayout(*Target::parse(text)).longDouble(); };
    test.expectEqual(kind("x86_64-linux"), FloatKind::F80);
    test.expectEqual(kind("x86_64-linux-android"), FloatKind::F128);
    test.expectEqual(kind("x86_64-windows-gnu"), FloatKind::F80);
    test.expectEqual(kind("x86_64-windows-msvc"), FloatKind::F64);
    test.expectEqual(kind("aarch64-linux"), FloatKind::F128);
    test.expectEqual(kind("aarch64-macos"), FloatKind::F64);
    const DataLayout host(Target::host());
    test.expectEqual(host.floatingPoint(host.longDouble()).size, sizeof(long double));
    test.expectEqual(host.floatingPoint(host.longDouble()).alignment, alignof(long double));
});

const TestCase Levels("CpuFeatures: levels include what they need", [](Test& test)
{
    const CpuFeatures v3 = *CpuFeatures::parse(Arch::X86_64, "x86-64-v3");
    const CpuFeatures v4 = *CpuFeatures::parse(Arch::X86_64, "x86-64-v4");
    test.expect(v3.has(CpuFeature::Avx2) && v3.has(CpuFeature::Sse3));
    test.expect(!v3.has(CpuFeature::Avx512F));
    test.expect(v4.includes(v3) && !v3.includes(v4));
    const CpuFeatures armV9 = *CpuFeatures::parse(Arch::AArch64, "armv9-a");
    test.expect(armV9.has(CpuFeature::Sve2) && armV9.has(CpuFeature::Lse));
    test.expect(!armV9.includes(v3));
});

const TestCase Changes("CpuFeatures: adds and removes dependent features", [](Test& test)
{
    const CpuFeatures noAvx = *CpuFeatures::parse(Arch::X86_64, "x86-64-v4,-avx,+aes");
    test.expect(!noAvx.has(CpuFeature::Avx2) && !noAvx.has(CpuFeature::Avx512VL));
    test.expect(noAvx.has(CpuFeature::Sse42) && noAvx.has(CpuFeature::Aes));
    test.expectEqual(CpuFeatures::parse(Arch::X86_64, "+sse4.1")->toString(), "sse3,ssse3,sse4.1");
    test.expectEqual(CpuFeatures::parse(Arch::X86_64, "")->toString(), "");
    test.expect(CpuFeatures::parse(Arch::AArch64, "+aes")->has(CpuFeature::ArmAes));
    for (const std::string_view text : {"pentium", "+sve", "+", "+avx,x86-64-v2", "+avx,native"})
    {
        test.expect(!CpuFeatures::parse(Arch::X86_64, text), text);
    }
});

const TestCase HostCpu("CpuFeatures: detects this machine", [](Test& test)
{
    const CpuFeatures host = CpuFeatures::host();
    test.expect(CpuFeatures::parse(host.arch(), "native") == host);
    std::printf("    host: %s %s\n", Target::host().toString().c_str(), host.toString().c_str());
#if defined(__x86_64__) && defined(__GNUC__)
    // The compiler's runtime library makes its own check.
    __builtin_cpu_init();
    test.expectEqual(host.has(CpuFeature::Popcnt), __builtin_cpu_supports("popcnt") != 0);
    test.expectEqual(host.has(CpuFeature::Avx), __builtin_cpu_supports("avx") != 0);
    test.expectEqual(host.has(CpuFeature::Avx2), __builtin_cpu_supports("avx2") != 0);
    test.expectEqual(host.has(CpuFeature::Fma), __builtin_cpu_supports("fma") != 0);
    test.expectEqual(host.has(CpuFeature::Bmi2), __builtin_cpu_supports("bmi2") != 0);
    test.expectEqual(host.has(CpuFeature::Avx512F), __builtin_cpu_supports("avx512f") != 0);
    test.expectEqual(host.has(CpuFeature::Avx512VL), __builtin_cpu_supports("avx512vl") != 0);
    test.expectEqual(host.has(CpuFeature::Avx512Vbmi2), __builtin_cpu_supports("avx512vbmi2") != 0);
#endif
});

} // namespace
} // namespace blitz::testing
