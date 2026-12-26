#pragma once

#include "blitz/base/handle.hpp"
#include "blitz/target/target.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace blitz::object
{

using Section = Handle<struct SectionTag>;
using Symbol = Handle<struct ObjectSymbolTag>;

enum class SectionKind : std::uint8_t
{
    Code,
    ReadOnly,
    RelocatedReadOnly, // Holds addresses, so a loader may have to write it once at the start.
    Data,
    ThreadData // The initial content for each thread.
};

// How a reference is written into the bytes of a section. S is the address of the symbol, A the
// addend and P the place itself.
enum class RelocationKind : std::uint8_t
{
    Absolute64,       // S + A
    Relative32,       // S + A - P
    X86Call32,        // The same for a call or jump, which may go through a jump table.
    X86TableLoad32,   // The place that holds S, in a `mov` that a linker may turn into `lea`.
    X86ThreadOffset32 // The distance of a thread-local symbol from the thread pointer.
};

struct Relocation
{
    std::uint64_t offset = 0;
    std::int64_t addend = 0;
    Symbol symbol;
    RelocationKind kind = RelocationKind::Absolute64;

    friend bool operator==(const Relocation&, const Relocation&) = default;
};

struct SectionData
{
    std::string name;
    SectionKind kind = SectionKind::Code;
    std::uint64_t alignment = 1;
    std::vector<std::uint8_t> bytes = {};
    std::uint64_t zeroTail = 0; // Zero bytes that follow `bytes`.
    std::vector<Relocation> relocations = {};
    // When valid, linkers keep only one of the sections that name an equal symbol here.
    Symbol group = {};

    [[nodiscard]] std::uint64_t size() const { return bytes.size() + zeroTail; }
};

enum class Binding : std::uint8_t
{
    Local, // Visible only in this object.
    Global,
    Weak // Gives way to a global definition. Without any definition, its address is zero.
};

enum class SymbolKind : std::uint8_t
{
    Unknown,
    Function,
    Data,
    ThreadLocal
};

enum class SymbolVisibility : std::uint8_t
{
    Default,
    Hidden,
    Protected
};

struct SymbolData
{
    std::string name;
    Section section = {}; // Invalid when the symbol is defined elsewhere.
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    Binding binding = Binding::Local;
    SymbolKind kind = SymbolKind::Unknown;
    SymbolVisibility visibility = SymbolVisibility::Default;

    [[nodiscard]] bool isDefined() const { return section.isValid(); }
};

// Machine code and data that still has to be linked, independent of any file format.
struct Object
{
    Target target;
    std::vector<SectionData> sections = {};
    std::vector<SymbolData> symbols = {};
};

} // namespace blitz::object
