#pragma once

#include "link/inputFile.hpp"

#include <cstdint>
#include <span>

namespace blitz::link
{

class Link;

// A section, or one entry of the unwind data, with its references.
struct Relocated
{
    const ObjectFile& file;
    const InputSection& section;
    std::span<const elf::RelocationEntry> relocations;
    std::span<const std::uint8_t> content;
    std::uint64_t skipped = 0; // Where the content starts in the section.
    std::uint64_t address = 0; // Of the content in the output, once it is known.
};

// How many references the loader has to complete.
struct DynamicCounts
{
    std::uint32_t relative = 0; // Those that only depend on where the file was loaded.
    std::uint32_t symbolic = 0;
};

// What the linker has to know about a processor.
class Machine
{
public:
    // The numbers of the relocations that a loader completes.
    struct DynamicTypes
    {
        std::uint32_t absolute;       // Symbol plus addend.
        std::uint32_t copy;           // The content of the symbol.
        std::uint32_t tableEntry;     // The address of the symbol.
        std::uint32_t jumpTarget;     // The same, but never a jump of the program itself.
        std::uint32_t relative;       // Where the file was loaded plus the addend.
        std::uint32_t indirect;       // What the function at the addend returns.
        std::uint32_t threadModule;   // The number of the file with the variable.
        std::uint32_t threadPosition; // Its place among the variables of that file.
        std::uint32_t threadOffset;   // Its distance from the thread pointer.
        std::uint32_t threadCall;     // A function and its argument that find the variable.
    };

    Machine(elf::Machine machine, const DynamicTypes& types, std::uint64_t jump, std::uint64_t page)
        : number(machine), dynamicTypes(types), jumpSize(jump), pageSize(page)
    {}

    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    virtual ~Machine() = default;

    // Notes what the references need. Reports those that cannot work.
    virtual DynamicCounts scan(Link& link, const Relocated& input) const = 0;

    // Completes the references in a copy of the content.
    virtual void relocate(Link& link, const Relocated& input,
                          std::span<std::uint8_t> output) const = 0;

    // Fills the space between functions. In a few sections, the program runs through it.
    virtual void fillCode(std::span<std::uint8_t> output, bool isReached) const = 0;

    // Writes code that jumps to the address in a table entry.
    virtual void writeJump(std::span<std::uint8_t> output, std::uint64_t place,
                           std::uint64_t tableEntry) const = 0;

    // The distance of the initial data at this address from the thread pointer.
    [[nodiscard]] virtual std::uint64_t threadOffset(const Link& link,
                                                     std::uint64_t address) const = 0;

    const elf::Machine number;
    const DynamicTypes dynamicTypes;
    const std::uint64_t jumpSize;
    const std::uint64_t pageSize; // The largest one that systems use.
};

// Null for a machine that the linker does not support yet.
[[nodiscard]] const Machine* findMachine(elf::Machine machine);

[[nodiscard]] const Machine& x86Machine();

} // namespace blitz::link
