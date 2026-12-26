#include "blitz/target/target.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>

namespace blitz
{
namespace
{

template <typename Value>
struct Spelling
{
    std::string_view text;
    Value value;
};

// The first spelling of each value is the one Blitz prints.
constexpr Spelling<Arch> ArchSpellings[] = {
    {"x86_64", Arch::X86_64},   {"amd64", Arch::X86_64},      {"x64", Arch::X86_64},
    {"aarch64", Arch::AArch64}, {"arm64", Arch::AArch64},     {"riscv64", Arch::RiscV64},
    {"wasm32", Arch::Wasm32},   {"riscv64gc", Arch::RiscV64},
};
constexpr Spelling<Os> OsSpellings[] = {
    {"none", Os::None},   {"linux", Os::Linux},     {"windows", Os::Windows},
    {"macos", Os::MacOS}, {"macosx", Os::MacOS},    {"darwin", Os::MacOS},
    {"ios", Os::IOS},     {"freebsd", Os::FreeBSD}, {"wasi", Os::Wasi},
    {"wasip1", Os::Wasi},
};
constexpr Spelling<Environment> EnvironmentSpellings[] = {
    {"none", Environment::None}, {"elf", Environment::None},        {"gnu", Environment::Gnu},
    {"musl", Environment::Musl}, {"android", Environment::Android}, {"msvc", Environment::Msvc},
};
constexpr std::string_view Vendors[] = {"unknown", "pc", "apple"};

template <typename Value>
std::optional<Value> findSpelling(std::span<const Spelling<Value>> spellings, std::string_view text)
{
    const auto found = std::ranges::find(spellings, text, &Spelling<Value>::text);
    return found == spellings.end() ? std::nullopt : std::optional(found->value);
}

template <typename Value>
std::string_view spell(std::span<const Spelling<Value>> spellings, Value value)
{
    return std::ranges::find(spellings, value, &Spelling<Value>::value)->text;
}

Environment defaultEnvironment(Os os)
{
    switch (os)
    {
    case Os::Linux:
        return Environment::Gnu;
    case Os::Windows:
        return Environment::Msvc;
    default:
        return Environment::None;
    }
}

bool isSupported(const Target& target)
{
    const auto [arch, os, environment] = target;
    if ((arch == Arch::Wasm32) != (os == Os::Wasi) && !(arch == Arch::Wasm32 && os == Os::None))
    {
        return false;
    }
    if (arch == Arch::RiscV64 && (os == Os::Windows || target.isApple()))
    {
        return false;
    }
    switch (environment)
    {
    case Environment::None:
        return os != Os::Linux && os != Os::Windows;
    case Environment::Gnu:
        return os == Os::Linux || os == Os::Windows;
    case Environment::Musl:
    case Environment::Android:
        return os == Os::Linux;
    case Environment::Msvc:
        return os == Os::Windows;
    }
    return false;
}

// Removes a version such as the `14.0` in `macosx14.0`.
std::string_view withoutVersion(std::string_view text)
{
    return text.substr(0, text.find_last_not_of("0123456789.") + 1);
}

} // namespace

Result<Target> Target::parse(std::string_view text)
{
    const auto unknown = [&](std::string_view part)
    { return failure(std::format("unknown part '{}' in target '{}'", part, text)); };
    std::array<std::string_view, 4> parts;
    std::size_t count = 0;
    for (std::string_view rest = text;;)
    {
        const std::size_t dash = rest.find('-');
        const std::string_view part = rest.substr(0, dash);
        const bool isVendor = count == 1 && std::ranges::contains(Vendors, part);
        if (!isVendor)
        {
            if (count == parts.size())
            {
                return unknown(part);
            }
            parts[count++] = part;
        }
        if (dash == std::string_view::npos)
        {
            break;
        }
        rest.remove_prefix(dash + 1);
    }

    const auto arch = findSpelling<Arch>(ArchSpellings, parts[0]);
    if (!arch)
    {
        return failure(std::format("unknown processor '{}' in target '{}'", parts[0], text));
    }
    if (count < 2)
    {
        return failure(std::format("target '{}' names no operating system", text));
    }
    // `wasip1` ends in a digit that is part of its name.
    auto os = findSpelling<Os>(OsSpellings, parts[1]);
    if (!os)
    {
        os = findSpelling<Os>(OsSpellings, withoutVersion(parts[1]));
    }
    if (!os)
    {
        return unknown(parts[1]);
    }
    if (count > 3)
    {
        return unknown(parts[3]);
    }
    Environment environment = defaultEnvironment(*os);
    if (count == 3)
    {
        const auto found =
            findSpelling<Environment>(EnvironmentSpellings, withoutVersion(parts[2]));
        if (!found)
        {
            return unknown(parts[2]);
        }
        environment = *found;
    }
    const Target target{.arch = *arch, .os = *os, .environment = environment};
    if (!isSupported(target))
    {
        return failure(std::format("target '{}' does not exist", text));
    }
    return target;
}

Target Target::host()
{
#if defined(__x86_64__) || defined(_M_X64)
    constexpr Arch arch = Arch::X86_64;
#elif defined(__aarch64__) || defined(_M_ARM64)
    constexpr Arch arch = Arch::AArch64;
#elif defined(__riscv) && __riscv_xlen == 64
    constexpr Arch arch = Arch::RiscV64;
#elif defined(__wasm32__)
    constexpr Arch arch = Arch::Wasm32;
#else
#error "Blitz does not know this processor yet"
#endif

#if defined(_WIN32) && defined(__MINGW32__)
    return {.arch = arch, .os = Os::Windows, .environment = Environment::Gnu};
#elif defined(_WIN32)
    return {.arch = arch, .os = Os::Windows, .environment = Environment::Msvc};
#elif defined(__APPLE__)
    return {.arch = arch, .os = Os::MacOS, .environment = Environment::None};
#elif defined(__ANDROID__)
    return {.arch = arch, .os = Os::Linux, .environment = Environment::Android};
#elif defined(__linux__) && defined(__GLIBC__)
    return {.arch = arch, .os = Os::Linux, .environment = Environment::Gnu};
#elif defined(__linux__)
    return {.arch = arch, .os = Os::Linux, .environment = Environment::Musl};
#elif defined(__FreeBSD__)
    return {.arch = arch, .os = Os::FreeBSD, .environment = Environment::None};
#elif defined(__wasi__)
    return {.arch = arch, .os = Os::Wasi, .environment = Environment::None};
#else
#error "Blitz does not know this operating system yet"
#endif
}

std::string Target::toString() const
{
    std::string text = std::format("{}-{}", archName(arch), spell<Os>(OsSpellings, os));
    if (environment != Environment::None)
    {
        text += '-';
        text += spell<Environment>(EnvironmentSpellings, environment);
    }
    return text;
}

ObjectFormat Target::objectFormat() const
{
    if (arch == Arch::Wasm32)
    {
        return ObjectFormat::Wasm;
    }
    if (os == Os::Windows)
    {
        return ObjectFormat::Coff;
    }
    return isApple() ? ObjectFormat::MachO : ObjectFormat::Elf;
}

std::string_view archName(Arch arch)
{
    return spell<Arch>(ArchSpellings, arch);
}

} // namespace blitz
