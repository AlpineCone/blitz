#pragma once

#include "link/outputSection.hpp"
#include "object/byteWriter.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// The parts of the output that the linker makes itself.
namespace blitz::link
{

// A table entry that the loader may have to complete.
struct TableEntry
{
    enum class Kind : std::uint8_t
    {
        Constant,
        Relative, // The value and where the file was loaded.
        Symbolic, // For a symbol, or for this file if the symbol is null.
        Indirect  // The function at the value returns the value to use.
    };

    std::uint32_t entry;
    Kind kind;
    std::uint64_t value;
    std::uint32_t type = 0; // Of the dynamic relocation.
    const Symbol* symbol = nullptr;
};

// Addresses that the code loads, because the linker or the code cannot know them in time.
class AddressTable final : public Chunk
{
public:
    AddressTable();

    void write(Link& link, std::span<std::uint8_t> output) override;

    // Reserves entries and returns the number of the first one.
    std::uint32_t reserve(std::uint32_t entries);

    // All entries, in the order of the symbols. The kinds are known before the addresses are.
    [[nodiscard]] std::vector<TableEntry> entries(const Link& link) const;

    [[nodiscard]] std::uint64_t entryAddress(std::uint32_t entry) const
    {
        return address + std::uint64_t{entry} * 8;
    }

    std::uint32_t moduleEntry = SymbolEntries::none; // For the variables of this file itself.
};

// Small pieces of code that jump to addresses from the table.
class JumpTable final : public Chunk
{
public:
    JumpTable();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

    [[nodiscard]] std::uint64_t entryAddress(std::uint32_t entry) const;

    std::vector<Symbol*> symbols;
};

// Variables of shared libraries that the program accesses as if they were its own.
class CopiedData final : public Chunk
{
public:
    explicit CopiedData(bool isReadOnly);

    // Reserves space and returns its offset.
    std::uint64_t reserve(std::uint64_t bytes, std::uint64_t bytesAlignment);

    // One for each copy.
    std::vector<Symbol*> symbols;
};

// The references that the loader completes when the program starts. First those that only
// depend on where the file was loaded, then those to symbols, and then those that call functions.
class DynamicRelocations final : public Chunk
{
public:
    DynamicRelocations();

    void measure(Link& link) override;
    // Writes one entry, from any thread.
    void put(Link& link, std::uint64_t position, std::uint64_t place, std::uint32_t kind,
             std::uint32_t symbol, std::uint64_t addend) const;
    // Sorts the entries that need symbols, once all are written.
    void sort(Link& link) const;

    std::uint64_t relativeCount = 0;
    std::uint64_t symbolicCount = 0;
    std::uint64_t indirectCount = 0;
};

class DynamicNames final : public Chunk
{
public:
    DynamicNames();

    std::uint32_t add(std::string_view text);
    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    object::NameTable table;
    std::unordered_map<std::string, std::uint32_t> known;
};

// The symbols that the loader knows about.
class DynamicSymbols final : public Chunk
{
public:
    DynamicSymbols();

    // Decides about the order and numbers the symbols.
    void finish(Link& link);
    void write(Link& link, std::span<std::uint8_t> output) override;

    std::vector<Symbol*> symbols; // The first entry of the table is empty and not listed.
    std::size_t firstFound = 0;   // The loader can find those from here on.

private:
    std::vector<std::uint32_t> nameOffsets;
};

// Lets the loader find a symbol by its name.
class SymbolHashes final : public Chunk
{
public:
    SymbolHashes();

    static std::uint32_t hash(std::string_view name);
    static std::uint32_t bucketCount(std::size_t symbolCount);

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;
};

// The versions of the symbols in `DynamicSymbols`.
class SymbolVersions final : public Chunk
{
public:
    SymbolVersions();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;
};

// Which versions the program needs from which library.
class VersionNeeds final : public Chunk
{
public:
    VersionNeeds();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    std::vector<std::uint8_t> content;
};

class VersionDefinitions final : public Chunk
{
public:
    VersionDefinitions();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    std::vector<std::uint8_t> content;
};

// Tells the loader where everything is.
class DynamicSection final : public Chunk
{
public:
    DynamicSection();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    [[nodiscard]] static std::vector<elf::DynamicEntry> entries(Link& link);
};

class InterpreterPath final : public Chunk
{
public:
    InterpreterPath();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;
};

// How to unwind the stack, from `.eh_frame` of all files.
class UnwindData final : public Chunk
{
public:
    UnwindData();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

    std::uint32_t functionCount = 0;

private:
    static void writeEntry(Link& link, const ObjectFile& file, const UnwindEntry& entry,
                           std::span<std::uint8_t> output, std::uint64_t address);
};

// A sorted list of functions, to find their unwind data fast.
class UnwindTable final : public Chunk
{
public:
    UnwindTable();

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;
};

// A hash of everything else, which identifies the file.
class BuildId final : public Chunk
{
public:
    BuildId();

    void write(Link& link, std::span<std::uint8_t> output) override;
    // Hashes the finished file.
    void complete(Link& link) const;
};

class NameSection final : public Chunk
{
public:
    explicit NameSection(std::string sectionName);
};

// The symbols for debuggers and other tools.
class DebugSymbols final : public Chunk
{
public:
    explicit DebugSymbols(NameSection& nameSection);

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    // The symbols of one file.
    struct Range
    {
        std::vector<const Symbol*> symbols;
        std::uint64_t firstSymbol = 0;
        std::uint64_t firstName = 0;
        std::uint64_t nameSize = 0;
    };

    NameSection& names;
    std::vector<Range> ranges; // The local ones of each file, then the others.
};

} // namespace blitz::link
