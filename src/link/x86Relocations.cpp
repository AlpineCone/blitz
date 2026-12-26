#include "link/state.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace blitz::link
{
namespace
{

using elf::RelocationEntry;

// Files can contain any 32-bit number here. S is the address of the symbol, A the addend, P the
// place of the reference, G the place of a table entry and T the thread pointer.
enum class Kind : std::uint32_t // NOLINT(performance-enum-size)
{
    None = 0,
    Absolute64 = 1,    // S + A
    Relative32 = 2,    // S + A - P
    TableOffset32 = 3, // G + A, from the start of the table.
    Jump32 = 4,        // Like `Relative32`, but it can go through the jump table.
    Copy = 5,
    TableAddress = 6,
    JumpTarget = 7,
    LoadAddress = 8,
    TableEntry32 = 9, // G + A - P
    Absolute32 = 10,  // Without a sign.
    Signed32 = 11,
    Absolute16 = 12,
    Relative16 = 13,
    Absolute8 = 14,
    Relative8 = 15,
    ThreadModule = 16,
    ThreadPosition64 = 17,
    ThreadOffset64 = 18,
    ThreadPair = 19,       // The table entries for a call of `__tls_get_addr`.
    ThreadModulePair = 20, // The same for all variables of this file.
    ThreadPosition32 = 21,
    ThreadTableEntry = 22, // A table entry with the distance to T.
    ThreadOffset32 = 23,
    Relative64 = 24,
    FromTable64 = 25,     // S + A - the start of the table.
    TablePosition32 = 26, // The start of the table + A - P
    TableOffset64 = 27,
    TableEntry64 = 28,
    TablePosition64 = 29,
    JumpFromTable64 = 31,
    Size32 = 32,
    Size64 = 33,
    ThreadCallEntry = 34, // A descriptor that finds a variable.
    ThreadCall = 35,
    ThreadDescriptor = 36,
    Indirect = 37,
    LoadedTableEntry = 41, // Like `TableEntry32`, in an instruction that can be changed.
    LongLoadedTableEntry = 42
};

constexpr Machine::DynamicTypes X86DynamicTypes = {
    .absolute = std::to_underlying(Kind::Absolute64),
    .copy = std::to_underlying(Kind::Copy),
    .tableEntry = std::to_underlying(Kind::TableAddress),
    .jumpTarget = std::to_underlying(Kind::JumpTarget),
    .relative = std::to_underlying(Kind::LoadAddress),
    .indirect = std::to_underlying(Kind::Indirect),
    .threadModule = std::to_underlying(Kind::ThreadModule),
    .threadPosition = std::to_underlying(Kind::ThreadPosition64),
    .threadOffset = std::to_underlying(Kind::ThreadOffset64),
    .threadCall = std::to_underlying(Kind::ThreadDescriptor)};

[[nodiscard]] Kind kindOf(const RelocationEntry& relocation)
{
    return static_cast<Kind>(std::uint32_t{relocation.type});
}

// How many bytes the reference changes. Zero for unknown kinds.
[[nodiscard]] std::size_t sizeOf(Kind kind)
{
    switch (kind)
    {
    case Kind::Absolute8:
    case Kind::Relative8:
        return 1;
    case Kind::Absolute16:
    case Kind::Relative16:
    case Kind::ThreadCall:
        return 2;
    case Kind::Relative32:
    case Kind::TableOffset32:
    case Kind::Jump32:
    case Kind::TableEntry32:
    case Kind::Absolute32:
    case Kind::Signed32:
    case Kind::ThreadPair:
    case Kind::ThreadModulePair:
    case Kind::ThreadPosition32:
    case Kind::ThreadTableEntry:
    case Kind::ThreadOffset32:
    case Kind::TablePosition32:
    case Kind::Size32:
    case Kind::ThreadCallEntry:
    case Kind::LoadedTableEntry:
    case Kind::LongLoadedTableEntry:
        return 4;
    case Kind::Absolute64:
    case Kind::ThreadPosition64:
    case Kind::ThreadOffset64:
    case Kind::Relative64:
    case Kind::FromTable64:
    case Kind::TableOffset64:
    case Kind::TableEntry64:
    case Kind::TablePosition64:
    case Kind::JumpFromTable64:
    case Kind::Size64:
        return 8;
    default:
        return 0;
    }
}

[[nodiscard]] std::uint64_t symbolSize(const Symbol& symbol)
{
    return symbol.file != nullptr ? std::uint64_t{symbol.file->entries[symbol.index].size} : 0;
}

// How a program finds a thread-local variable. The later ones are faster.
enum class ThreadAccess : std::uint8_t
{
    Call,       // It asks the loader.
    TableEntry, // The loader puts the distance to the thread pointer into a table.
    Constant    // The linker knows the distance.
};

[[nodiscard]] ThreadAccess threadAccess(const Link& link, const Symbol& symbol)
{
    return link.isShared()     ? ThreadAccess::Call
           : symbol.isImported ? ThreadAccess::TableEntry
                               : ThreadAccess::Constant;
}

enum class DynamicKind : std::uint8_t
{
    None,
    Relative,
    Symbolic
};

// Whether the loader has to complete an address in the section.
[[nodiscard]] DynamicKind dynamicKind(const Link& link, const InputSection& section,
                                      const Symbol& symbol)
{
    if (!section.isLoaded())
    {
        return DynamicKind::None;
    }
    if (symbol.isImported)
    {
        return link.canMove() || section.isWritable() ? DynamicKind::Symbolic : DynamicKind::None;
    }
    return link.canMove() && !symbol.isAbsolute() ? DynamicKind::Relative : DynamicKind::None;
}

// What becomes of an instruction that uses a table entry.
enum class Load : std::uint8_t
{
    Unchanged,
    Address, // `mov` from the table becomes `lea`.
    Call,    // `call` and `jmp` through the table become direct ones.
    Jump
};

[[nodiscard]] Load simplifiedLoad(const Relocated& input, const RelocationEntry& relocation,
                                  const Symbol& symbol)
{
    const std::uint64_t offset = relocation.offset - input.skipped;
    if (symbol.isImported || symbol.isAbsolute() || relocation.addend != -4 || offset < 2)
    {
        return Load::Unchanged;
    }
    const std::uint8_t operation = input.content[offset - 2];
    const std::uint8_t operand = input.content[offset - 1];
    if (operation == 0x8b)
    {
        return Load::Address;
    }
    // Going through the table is the direct way for a function that is chosen at the start.
    if (operation != 0xff || symbol.isIndirect())
    {
        return Load::Unchanged;
    }
    return operand == 0x15 ? Load::Call : operand == 0x25 ? Load::Jump : Load::Unchanged;
}

[[nodiscard]] bool isJumpThroughTable(const Relocated& input, const RelocationEntry& relocation)
{
    const std::uint64_t offset = relocation.offset - input.skipped;
    return offset >= 2 && input.content[offset - 2] == 0xff &&
           (input.content[offset - 1] == 0x15 || input.content[offset - 1] == 0x25);
}

// Whether the instruction that loads a distance from the table can use a constant instead: a
// `mov` or `add` with a 64-bit register.
[[nodiscard]] bool canUseConstantOffset(const Relocated& input, const RelocationEntry& relocation)
{
    const std::uint64_t offset = relocation.offset - input.skipped;
    return offset >= 3 && (input.content[offset - 3] & 0xfb) == 0x48 &&
           (input.content[offset - 2] == 0x8b || input.content[offset - 2] == 0x03);
}

// Names the function or variable at a place in a section, for messages.
[[nodiscard]] std::string describePlace(const Relocated& input, std::uint64_t offset)
{
    for (std::size_t index = 0; index < input.file.entries.size(); ++index)
    {
        const elf::SymbolEntry& entry = input.file.entries[index];
        if (input.file.sectionNumber(index) == input.section.index && entry.value <= offset &&
            offset - entry.value < entry.size)
        {
            return std::format("`{}` in {}", input.file.entryName(entry), input.file.name);
        }
    }
    return std::format("the section `{}` of {}", input.section.name, input.file.name);
}

void report(Link& link, const Relocated& input, const RelocationEntry& relocation,
            std::string_view text)
{
    link.problems.add(input.file.number,
                      std::uint64_t{input.section.index} << 32 | relocation.offset,
                      std::format("{} {}", describePlace(input, relocation.offset), text));
}

void reportNotMovable(Link& link, const Relocated& input, const RelocationEntry& relocation,
                      const Symbol& symbol)
{
    report(link, input, relocation,
           std::format("refers to `{}` in a way that only works at a fixed address. Compile it "
                       "with {}",
                       symbol.name, link.isShared() ? "-fPIC" : "-fPIE"));
}

class Scanner
{
public:
    Scanner(Link& state, const Relocated& source) : link(state), input(source) {}

    DynamicCounts run()
    {
        for (position = 0; position < input.relocations.size(); ++position)
        {
            const RelocationEntry& relocation = input.relocations[position];
            const Kind kind = kindOf(relocation);
            if (kind == Kind::None)
            {
                continue;
            }
            const std::uint64_t offset = relocation.offset - input.skipped;
            const std::size_t size = sizeOf(kind);
            if (size == 0)
            {
                report(link, input, relocation,
                       std::format("has a reference of the unknown kind {}",
                                   std::uint32_t{relocation.type}));
                continue;
            }
            if (relocation.symbol >= input.file.symbols.size() || offset > input.content.size() ||
                size > input.content.size() - offset)
            {
                report(link, input, relocation, "has a damaged reference");
                continue;
            }
            Symbol& symbol = input.file.symbolOf(relocation);
            if (isUsable(relocation, symbol))
            {
                scan(relocation, kind, symbol);
            }
        }
        return counts;
    }

private:
    [[nodiscard]] bool isUsable(const RelocationEntry& relocation, const Symbol& symbol)
    {
        if (symbol.section != nullptr && !symbol.section->isPlaced())
        {
            report(link, input, relocation,
                   std::format("refers to `{}`, which was left out because another file has it too",
                               symbol.name));
            return false;
        }
        const bool isMissing = symbol.file == nullptr && !symbol.isImported &&
                               !symbol.isLinkerDefined && relocation.symbol != 0;
        const elf::SymbolEntry& entry = input.file.entries[relocation.symbol];
        if (isMissing && entry.binding() != elf::SymbolBinding::Weak &&
            !link.options.allowsUndefined)
        {
            link.problems.addMissing(symbol.name, input.file.number,
                                     std::uint64_t{input.section.index} << 32 | relocation.offset,
                                     describePlace(input, relocation.offset));
            return false;
        }
        return true;
    }

    // A library has the definition, but the code needs a fixed address.
    void bindToProgram(const RelocationEntry& relocation, Symbol& symbol)
    {
        if (link.isShared() || symbol.file == nullptr)
        {
            reportNotMovable(link, input, relocation, symbol);
        }
        else if (symbol.isFunction())
        {
            symbol.require(need::Jump | need::FixedJump);
        }
        else
        {
            symbol.require(need::Copy);
        }
    }

    void scanAddress(const RelocationEntry& relocation, Symbol& symbol)
    {
        const DynamicKind dynamic = dynamicKind(link, input.section, symbol);
        if (dynamic == DynamicKind::None)
        {
            if (symbol.isImported)
            {
                bindToProgram(relocation, symbol);
            }
            return;
        }
        if (!input.section.isWritable())
        {
            reportNotMovable(link, input, relocation, symbol);
            return;
        }
        if (dynamic == DynamicKind::Symbolic)
        {
            symbol.require(need::Dynamic);
            ++counts.symbolic;
        }
        else
        {
            ++counts.relative;
        }
    }

    // The call of `__tls_get_addr` that belongs to the reference before it.
    [[nodiscard]] bool hasThreadCall() const
    {
        if (position + 1 >= input.relocations.size())
        {
            return false;
        }
        const Kind next = kindOf(input.relocations[position + 1]);
        return next == Kind::Jump32 || next == Kind::Relative32 || next == Kind::TableEntry32 ||
               next == Kind::LoadedTableEntry || next == Kind::LongLoadedTableEntry;
    }

    void scan(const RelocationEntry& relocation, Kind kind, Symbol& symbol)
    {
        if (symbol.isIndirect())
        {
            const bool isDirect = (kind == Kind::LoadedTableEntry || kind == Kind::TableEntry32) &&
                                  isJumpThroughTable(input, relocation);
            symbol.require(isDirect ? need::JumpTarget : need::Jump | need::JumpTarget);
        }
        switch (kind)
        {
        case Kind::Absolute64:
            scanAddress(relocation, symbol);
            break;
        case Kind::Absolute32:
        case Kind::Signed32:
        case Kind::Absolute16:
        case Kind::Absolute8:
            if (link.canMove() && !symbol.isAbsolute())
            {
                reportNotMovable(link, input, relocation, symbol);
            }
            else if (symbol.isImported)
            {
                bindToProgram(relocation, symbol);
            }
            break;
        case Kind::Relative32:
        case Kind::Relative64:
        case Kind::Relative16:
        case Kind::Relative8:
        case Kind::FromTable64:
            if (symbol.isImported)
            {
                if (link.isShared() && symbol.isFunction())
                {
                    symbol.require(need::Jump);
                }
                else
                {
                    bindToProgram(relocation, symbol);
                }
            }
            break;
        case Kind::Jump32:
        case Kind::JumpFromTable64:
            if (symbol.isImported)
            {
                symbol.require(need::Jump);
            }
            break;
        case Kind::LoadedTableEntry:
        case Kind::LongLoadedTableEntry:
        case Kind::TableEntry32:
        case Kind::TableEntry64:
        case Kind::TableOffset32:
        case Kind::TableOffset64:
            scanTableEntry(relocation, kind, symbol);
            break;
        case Kind::ThreadPair:
        case Kind::ThreadModulePair:
            scanThreadCall(relocation, kind, symbol);
            break;
        case Kind::ThreadTableEntry:
            if (link.isShared() || symbol.isImported || !canUseConstantOffset(input, relocation))
            {
                symbol.require(need::ThreadOffset);
            }
            break;
        case Kind::ThreadCallEntry:
            if (relocation.offset - input.skipped < 3)
            {
                reportUnknownCode(relocation);
                break;
            }
            requireThread(symbol, need::ThreadCall);
            break;
        case Kind::ThreadOffset32:
        case Kind::ThreadOffset64:
            if (link.isShared() || symbol.isImported)
            {
                reportNotMovable(link, input, relocation, symbol);
            }
            break;
        default:
            break;
        }
    }

    void scanTableEntry(const RelocationEntry& relocation, Kind kind, Symbol& symbol)
    {
        const bool isChangeable =
            kind == Kind::LoadedTableEntry || kind == Kind::LongLoadedTableEntry;
        if (isChangeable && simplifiedLoad(input, relocation, symbol) != Load::Unchanged)
        {
            return;
        }
        if (!symbol.isIndirect() || !isJumpThroughTable(input, relocation))
        {
            symbol.require(need::Address);
        }
    }

    void requireThread(Symbol& symbol, std::uint32_t call) const
    {
        const ThreadAccess access = threadAccess(link, symbol);
        if (access != ThreadAccess::Constant)
        {
            symbol.require(access == ThreadAccess::Call ? call : need::ThreadOffset);
        }
    }

    void reportUnknownCode(const RelocationEntry& relocation)
    {
        report(link, input, relocation,
               "finds a thread-local variable with instructions that the linker does not know");
    }

    void scanThreadCall(const RelocationEntry& relocation, Kind kind, Symbol& symbol)
    {
        const std::uint64_t offset = relocation.offset - input.skipped;
        if (!hasThreadCall() || offset < 4 || input.content.size() - offset < 12)
        {
            reportUnknownCode(relocation);
            return;
        }
        if (kind == Kind::ThreadPair)
        {
            requireThread(symbol, need::ThreadPair);
        }
        else if (link.isShared())
        {
            link.usesModuleEntry.store(true, std::memory_order_relaxed);
        }
        if (!link.isShared())
        {
            ++position; // The call disappears.
        }
    }

    Link& link;
    const Relocated& input;
    std::size_t position = 0;
    DynamicCounts counts;
};

class Relocator
{
public:
    Relocator(Link& state, const Relocated& source, std::span<std::uint8_t> place)
        : link(state), input(source), output(place), nextRelative(source.section.firstRelative),
          nextSymbolic(source.section.firstSymbolic)
    {}

    void run()
    {
        for (position = 0; position < input.relocations.size(); ++position)
        {
            const RelocationEntry& relocation = input.relocations[position];
            const Kind kind = kindOf(relocation);
            if (kind != Kind::None)
            {
                offset = relocation.offset - input.skipped;
                apply(relocation, kind, input.file.symbolOf(relocation));
            }
        }
    }

private:
    [[nodiscard]] std::uint64_t entryAddress(std::uint32_t entry) const
    {
        return link.addresses->entryAddress(entry);
    }

    template <typename Number>
    void put(Number value)
    {
        const Little<Number> bytes = value;
        std::memcpy(output.data() + offset, &bytes, sizeof(bytes));
    }

    void putCode(std::uint64_t start, std::span<const std::uint8_t> code)
    {
        std::memcpy(output.data() + start, code.data(), code.size());
    }

    void reportRange(std::uint64_t value)
    {
        const RelocationEntry& relocation = input.relocations[position];
        report(link, input, relocation,
               std::format("refers to `{}`, but the value {:#x} does not fit",
                           input.file.symbolOf(relocation).name, value));
    }

    void putSigned32(std::uint64_t value)
    {
        const auto number = static_cast<std::int64_t>(value);
        if (number != static_cast<std::int32_t>(number))
        {
            reportRange(value);
        }
        put(static_cast<std::uint32_t>(value));
    }

    void putUnsigned32(std::uint64_t value)
    {
        if (value != static_cast<std::uint32_t>(value))
        {
            reportRange(value);
        }
        put(static_cast<std::uint32_t>(value));
    }

    // Small fields are used with and without a sign.
    template <typename Number>
    void putSmall(std::uint64_t value)
    {
        const auto number = static_cast<std::int64_t>(value);
        const std::int64_t limit = std::int64_t{1} << (8 * sizeof(Number));
        if (number < -limit / 2 || number >= limit)
        {
            reportRange(value);
        }
        put(static_cast<Number>(value));
    }

    void apply(const RelocationEntry& relocation, Kind kind, const Symbol& symbol)
    {
        std::uint64_t addend = static_cast<std::uint64_t>(std::int64_t{relocation.addend});
        std::uint64_t target = 0;
        if (symbol.type == elf::SymbolType::Section && symbol.section != nullptr &&
            symbol.section->pieces != nullptr)
        {
            const auto [piece, rest] = symbol.section->pieces->find(symbol.value + addend);
            target = piece != nullptr ? piece->address() + rest : 0;
            addend = 0;
        }
        else
        {
            target = link.visibleAddress(symbol);
        }
        const std::uint64_t place = input.address + offset;
        const std::uint64_t table = link.addresses->address;
        const SymbolEntries& entries = link.entriesOf(symbol);
        switch (kind)
        {
        case Kind::Absolute64:
            applyAddress(symbol, target, addend);
            break;
        case Kind::Absolute32:
            putUnsigned32(target + addend);
            break;
        case Kind::Signed32:
            putSigned32(target + addend);
            break;
        case Kind::Absolute16:
            putSmall<std::uint16_t>(target + addend);
            break;
        case Kind::Absolute8:
            putSmall<std::uint8_t>(target + addend);
            break;
        case Kind::Relative32:
        case Kind::Jump32:
            // Without a definition, the call never happens.
            putSigned32((entries.jump != SymbolEntries::none ? link.callAddress(symbol) : target) +
                        addend - place);
            break;
        case Kind::Relative64:
            put((entries.jump != SymbolEntries::none ? link.callAddress(symbol) : target) + addend -
                place);
            break;
        case Kind::Relative16:
            putSmall<std::uint16_t>(target + addend - place);
            break;
        case Kind::Relative8:
            putSmall<std::uint8_t>(target + addend - place);
            break;
        case Kind::FromTable64:
            put(target + addend - table);
            break;
        case Kind::JumpFromTable64:
            put(link.callAddress(symbol) + addend - table);
            break;
        case Kind::TablePosition32:
            putSigned32(table + addend - place);
            break;
        case Kind::TablePosition64:
            put(table + addend - place);
            break;
        case Kind::TableOffset32:
            putSigned32(entryAddress(entries.address) + addend - table);
            break;
        case Kind::TableOffset64:
            put(entryAddress(entries.address) + addend - table);
            break;
        case Kind::TableEntry64:
            put(entryAddress(entries.address) + addend - place);
            break;
        case Kind::TableEntry32:
        case Kind::LoadedTableEntry:
        case Kind::LongLoadedTableEntry:
            applyLoad(relocation, kind, symbol, target);
            break;
        case Kind::Size32:
            putUnsigned32(symbolSize(symbol) + addend);
            break;
        case Kind::Size64:
            put(symbolSize(symbol) + addend);
            break;
        case Kind::ThreadPair:
            applyThreadPair(symbol, target, addend);
            break;
        case Kind::ThreadModulePair:
            applyModulePair(addend);
            break;
        case Kind::ThreadPosition32:
            // Code that asked for the start of all variables now has the thread pointer.
            putSigned32(!link.isShared() ? threadOffset(target) + addend
                                         : target + addend - link.threadSegment.address);
            break;
        case Kind::ThreadPosition64:
            put(!link.isShared() ? threadOffset(target) + addend
                                 : target + addend - link.threadSegment.address);
            break;
        case Kind::ThreadOffset32:
            putSigned32(threadOffset(target) + addend);
            break;
        case Kind::ThreadOffset64:
            put(threadOffset(target) + addend);
            break;
        case Kind::ThreadTableEntry:
            applyThreadEntry(symbol, target, addend);
            break;
        case Kind::ThreadCallEntry:
            applyThreadDescriptor(symbol, target, addend);
            break;
        case Kind::ThreadCall:
            if (threadAccess(link, symbol) != ThreadAccess::Call)
            {
                constexpr std::array<std::uint8_t, 2> nothing = {0x66, 0x90};
                putCode(offset, nothing);
            }
            break;
        default:
            break;
        }
    }

    [[nodiscard]] std::uint64_t threadOffset(std::uint64_t target) const
    {
        return link.machine.threadOffset(link, target);
    }

    void applyAddress(const Symbol& symbol, std::uint64_t target, std::uint64_t addend)
    {
        switch (dynamicKind(link, input.section, symbol))
        {
        case DynamicKind::None:
            put(target + addend);
            break;
        case DynamicKind::Relative:
            put(target + addend);
            link.dynamicRelocations->put(link, nextRelative++, input.address + offset,
                                         X86DynamicTypes.relative, 0, target + addend);
            break;
        case DynamicKind::Symbolic:
            link.dynamicRelocations->put(link, nextSymbolic++, input.address + offset,
                                         X86DynamicTypes.absolute, link.entriesOf(symbol).dynamic,
                                         addend);
            break;
        }
    }

    void applyLoad(const RelocationEntry& relocation, Kind kind, const Symbol& symbol,
                   std::uint64_t target)
    {
        const std::uint64_t place = input.address + offset;
        const auto addend = static_cast<std::uint64_t>(std::int64_t{relocation.addend});
        const Load load = kind == Kind::TableEntry32 ? Load::Unchanged
                                                     : simplifiedLoad(input, relocation, symbol);
        switch (load)
        {
        case Load::Unchanged:
        {
            const SymbolEntries& entries = link.entriesOf(symbol);
            const bool isDirect = symbol.isIndirect() && isJumpThroughTable(input, relocation);
            putSigned32(entryAddress(isDirect ? entries.jumpTarget : entries.address) + addend -
                        place);
            break;
        }
        case Load::Address:
            output[offset - 2] = 0x8d;
            putSigned32(target + addend - place);
            break;
        case Load::Call:
            output[offset - 2] = 0x67; // Has no effect, and fills the space.
            output[offset - 1] = 0xe8;
            putSigned32(target + addend - place);
            break;
        case Load::Jump:
            output[offset - 2] = 0xe9;
            --offset;
            putSigned32(target + addend + 1 - place);
            output[offset + 4] = 0x90;
            break;
        }
    }

    void applyThreadPair(const Symbol& symbol, std::uint64_t target, std::uint64_t addend)
    {
        const ThreadAccess access = threadAccess(link, symbol);
        if (access == ThreadAccess::Call)
        {
            putSigned32(entryAddress(link.entriesOf(symbol).threadPair) + addend -
                        (input.address + offset));
            return;
        }
        ++position;
        if (access == ThreadAccess::Constant)
        {
            constexpr std::array<std::uint8_t, 12> code = {
                0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, // mov rax, fs:[0]
                0x48, 0x8d, 0x80};                        // lea rax, [rax + offset]
            putCode(offset - 4, code);
            offset += 8;
            putSigned32(threadOffset(target) + addend + 4);
        }
        else
        {
            constexpr std::array<std::uint8_t, 12> code = {
                0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, // mov rax, fs:[0]
                0x48, 0x03, 0x05};                        // add rax, [rip + entry]
            putCode(offset - 4, code);
            offset += 8;
            putSigned32(entryAddress(link.entriesOf(symbol).threadOffset) + addend -
                        (input.address + offset));
        }
    }

    void applyModulePair(std::uint64_t addend)
    {
        if (link.isShared())
        {
            putSigned32(entryAddress(link.addresses->moduleEntry) + addend -
                        (input.address + offset));
            return;
        }
        ++position;
        const Kind call = kindOf(input.relocations[position]);
        // mov rax, fs:[0], after prefixes that fill the space.
        constexpr std::array<std::uint8_t, 13> code = {0x66, 0x66, 0x66, 0x66, 0x64, 0x48, 0x8b,
                                                       0x04, 0x25, 0,    0,    0,    0};
        const bool isLong = call != Kind::Jump32 && call != Kind::Relative32;
        putCode(offset - 3, std::span(code).subspan(isLong ? 0 : 1));
    }

    void applyThreadEntry(const Symbol& symbol, std::uint64_t target, std::uint64_t addend)
    {
        const std::uint32_t entry = link.entriesOf(symbol).threadOffset;
        if (link.isShared() || symbol.isImported ||
            !canUseConstantOffset(input, input.relocations[position]))
        {
            putSigned32(entryAddress(entry) + addend - (input.address + offset));
            return;
        }
        // mov reg, offset  or  add reg, offset
        const bool isAdd = output[offset - 2] == 0x03;
        const auto reg = static_cast<std::uint8_t>(output[offset - 1] >> 3 & 7);
        output[offset - 3] = output[offset - 3] == 0x4c ? 0x49 : 0x48;
        output[offset - 2] = isAdd ? 0x81 : 0xc7;
        output[offset - 1] = static_cast<std::uint8_t>(0xc0 | reg);
        putSigned32(threadOffset(target) + addend + 4);
    }

    void applyThreadDescriptor(const Symbol& symbol, std::uint64_t target, std::uint64_t addend)
    {
        const SymbolEntries& entries = link.entriesOf(symbol);
        const std::uint64_t place = input.address + offset;
        const auto reg = static_cast<std::uint8_t>(output[offset - 1] >> 3 & 7);
        switch (threadAccess(link, symbol))
        {
        case ThreadAccess::Call:
            putSigned32(entryAddress(entries.threadCall) + addend - place);
            break;
        case ThreadAccess::TableEntry:
            output[offset - 2] = 0x8b; // mov reg, [rip + entry]
            putSigned32(entryAddress(entries.threadOffset) + addend - place);
            break;
        case ThreadAccess::Constant:
            // mov reg, offset
            output[offset - 3] = output[offset - 3] == 0x4c ? 0x49 : 0x48;
            output[offset - 2] = 0xc7;
            output[offset - 1] = static_cast<std::uint8_t>(0xc0 | reg);
            putSigned32(threadOffset(target) + addend + 4);
            break;
        }
    }

    Link& link;
    const Relocated& input;
    std::span<std::uint8_t> output;
    std::uint64_t nextRelative;
    std::uint64_t nextSymbolic;
    std::size_t position = 0;
    std::uint64_t offset = 0; // Of the current reference in the output.
};

// Sections that are not loaded only contain plain references, mostly in debug information.
void relocateDebugInfo(Link& link, const Relocated& input, std::span<std::uint8_t> output)
{
    // These lists end with zeros, so code that was left out gets another value.
    const bool isList = input.section.name == ".debug_loc" || input.section.name == ".debug_ranges";
    for (const RelocationEntry& relocation : input.relocations)
    {
        const Kind kind = kindOf(relocation);
        const std::size_t size = sizeOf(kind);
        if (kind == Kind::None)
        {
            continue;
        }
        if (size == 0 || relocation.symbol >= input.file.symbols.size() ||
            relocation.offset > output.size() || size > output.size() - relocation.offset)
        {
            report(link, input, relocation, "has a damaged reference");
            continue;
        }
        const Symbol& symbol = input.file.symbolOf(relocation);
        std::uint64_t value = static_cast<std::uint64_t>(std::int64_t{relocation.addend});
        if (symbol.section != nullptr && !symbol.section->isPlaced())
        {
            value = isList ? 1 : 0;
        }
        else if (symbol.type == elf::SymbolType::Section && symbol.section != nullptr &&
                 symbol.section->pieces != nullptr)
        {
            const auto [piece, rest] = symbol.section->pieces->find(symbol.value + value);
            value = piece != nullptr ? piece->address() + rest : 0;
        }
        else if (kind == Kind::Size32 || kind == Kind::Size64)
        {
            value += symbolSize(symbol);
        }
        else
        {
            value += symbol.address();
        }
        if (kind == Kind::ThreadPosition32 || kind == Kind::ThreadPosition64)
        {
            value -= link.threadSegment.address;
        }
        const Little64 bytes = value;
        if (kind == Kind::Absolute64 || kind == Kind::Absolute32 || kind == Kind::Signed32 ||
            kind == Kind::Absolute16 || kind == Kind::Absolute8 || kind == Kind::Size32 ||
            kind == Kind::Size64 || kind == Kind::ThreadPosition32 ||
            kind == Kind::ThreadPosition64)
        {
            std::memcpy(output.data() + relocation.offset, &bytes, size);
        }
        else
        {
            report(link, input, relocation, "has a reference that needs a loaded section");
        }
    }
}

class X86Machine final : public Machine
{
public:
    X86Machine() : Machine(elf::Machine::X86_64, X86DynamicTypes, 16, 0x1000) {}

    DynamicCounts scan(Link& link, const Relocated& input) const override
    {
        return Scanner(link, input).run();
    }

    void relocate(Link& link, const Relocated& input, std::span<std::uint8_t> output) const override
    {
        if (input.section.isLoaded())
        {
            Relocator(link, input, output).run();
        }
        else
        {
            relocateDebugInfo(link, input, output);
        }
    }

    void fillCode(std::span<std::uint8_t> output, bool isReached) const override
    {
        // Either does nothing or stops the program.
        std::ranges::fill(output, isReached ? std::uint8_t{0x90} : std::uint8_t{0xcc});
    }

    void writeJump(std::span<std::uint8_t> output, std::uint64_t place,
                   std::uint64_t tableEntry) const override
    {
        constexpr std::array<std::uint8_t, 16> code = {
            0xf3, 0x0f, 0x1e, 0xfa,          // endbr64
            0xff, 0x25, 0,    0,    0,    0, // jmp [rip + entry]
            0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc};
        std::ranges::copy(code, output.begin());
        const Little32 distance = static_cast<std::uint32_t>(tableEntry - (place + 10));
        std::memcpy(output.data() + 6, &distance, sizeof(distance));
    }

    [[nodiscard]] std::uint64_t threadOffset(const Link& link, std::uint64_t address) const override
    {
        // The variables are just before the thread pointer.
        const elf::SegmentHeader& segment = link.threadSegment;
        return address - alignTo(segment.address + segment.memorySize, segment.alignment);
    }
};

} // namespace

const Machine& x86Machine()
{
    static const X86Machine machine;
    return machine;
}

const Machine* findMachine(elf::Machine machine)
{
    return machine == elf::Machine::X86_64 ? &x86Machine() : nullptr;
}

} // namespace blitz::link
