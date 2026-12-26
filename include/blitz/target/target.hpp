#pragma once

#include "blitz/base/diagnostics.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace blitz
{

enum class Arch : std::uint8_t
{
    X86_64,
    AArch64,
    RiscV64,
    Wasm32
};
enum class Os : std::uint8_t
{
    None,
    Linux,
    Windows,
    MacOS,
    IOS,
    FreeBSD,
    Wasi
};
enum class Environment : std::uint8_t
{
    None,
    Gnu,
    Musl,
    Android,
    Msvc
};
enum class ObjectFormat : std::uint8_t
{
    Elf,
    Coff,
    MachO,
    Wasm
};

// The machine and system that code is generated for.
struct Target
{
    Arch arch;
    Os os;
    Environment environment;

    // Accepts Blitz names such as `x86_64-linux-gnu` and `aarch64-macos`, and the longer names
    // that gcc and clang use, such as `arm64-apple-macosx14.0`.
    static Result<Target> parse(std::string_view text);
    // The system this library was built for.
    static Target host();

    [[nodiscard]] std::string toString() const;
    [[nodiscard]] ObjectFormat objectFormat() const;

    [[nodiscard]] bool isApple() const { return os == Os::MacOS || os == Os::IOS; }

    friend bool operator==(const Target&, const Target&) = default;
};

[[nodiscard]] std::string_view archName(Arch arch);

} // namespace blitz
