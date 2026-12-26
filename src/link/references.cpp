#include "link/state.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <utility>

// Finds out what the references need, and reserves space for it.
namespace blitz::link
{
namespace
{

void scanFile(Link& link, ObjectFile& file)
{
    for (InputSection& section : file.sections)
    {
        if (!section.isAlive || !section.isLoaded() || section.relocations.empty())
        {
            continue;
        }
        const DynamicCounts counts = link.machine.scan(link, {.file = file,
                                                              .section = section,
                                                              .relocations = section.relocations,
                                                              .content = section.content});
        section.relativeCount = counts.relative;
        section.symbolicCount = counts.symbolic;
    }
    const auto scanUnwind = [&](const UnwindEntry& entry)
    {
        link.machine.scan(link, {.file = file,
                                 .section = *entry.section,
                                 .relocations = entry.relocations,
                                 .content = entry.content,
                                 .skipped = entry.inputOffset});
    };
    for (const UnwindEntry& entry : file.unwindEntries)
    {
        if (entry.isAlive)
        {
            file.unwindCommons[entry.common].isAlive = true;
            scanUnwind(entry);
        }
    }
    for (const UnwindEntry& entry : file.unwindCommons)
    {
        if (entry.isAlive)
        {
            scanUnwind(entry);
        }
    }
}

// Copies variables from libraries into the program, as code with fixed addresses expects.
void reserveCopies(Link& link)
{
    for (const std::unique_ptr<SharedFile>& library : link.libraries)
    {
        std::vector<std::size_t> copied;
        for (std::size_t index = library->firstGlobal; index < library->symbols.size(); ++index)
        {
            const Symbol* const symbol = library->symbols[index];
            if (symbol != nullptr && symbol->file == library.get() && symbol->index == index &&
                (symbol->needs.load(std::memory_order_relaxed) & need::Copy) != 0)
            {
                copied.push_back(index);
            }
        }
        // The other names of the same variable have to find the copy too.
        std::map<std::uint64_t, std::pair<CopiedData*, std::uint64_t>> places;
        for (const std::size_t index : copied)
        {
            const elf::SymbolEntry& entry = library->entries[index];
            if (places.contains(entry.value))
            {
                continue;
            }
            if (entry.size == 0)
            {
                link.problems.add(library->number, index,
                                  std::format("the program has to copy `{}` from {}, which does "
                                              "not tell its size. Compile the program with -fPIE",
                                              library->symbols[index]->name, library->name));
                continue;
            }
            CopiedData* const copies =
                library->isReadOnly(entry) ? link.readOnlyCopies : link.copies;
            places[entry.value] = {copies,
                                   copies->reserve(entry.size, library->alignmentOf(entry))};
            copies->symbols.push_back(library->symbols[index]);
        }
        for (std::size_t index = library->firstGlobal;
             index < library->symbols.size() && !places.empty(); ++index)
        {
            const elf::SymbolEntry& entry = library->entries[index];
            Symbol* const symbol = library->symbols[index];
            const auto place = places.find(entry.value);
            if (symbol != nullptr && symbol->file == library.get() && symbol->index == index &&
                place != places.end() && entry.type() != elf::SymbolType::ThreadLocal &&
                entry.section != elf::UndefinedSection && entry.section != elf::AbsoluteSection)
            {
                symbol->copy = place->second.first;
                symbol->value = place->second.second;
            }
        }
    }
}

[[nodiscard]] bool isListed(const Symbol& symbol)
{
    return symbol.needs.load(std::memory_order_relaxed) != 0 || symbol.isExported ||
           symbol.isCopied();
}

// Collects the symbols that need more than an address, in an order that does not depend on the
// threads.
void listSymbols(Link& link)
{
    std::vector<InputFile*> files;
    std::ranges::transform(link.objects, std::back_inserter(files),
                           [](const auto& file) { return file.get(); });
    std::ranges::transform(link.libraries, std::back_inserter(files),
                           [](const auto& file) { return file.get(); });
    std::vector<std::vector<Symbol*>> lists(files.size() + 1);
    link.inParallel(files.size(), [&](std::size_t position)
    {
        const InputFile& file = *files[position];
        for (std::size_t index = 0; index < file.symbols.size(); ++index)
        {
            Symbol* const symbol = file.symbols[index];
            if (symbol != nullptr && symbol->file == &file && symbol->index == index &&
                isListed(*symbol))
            {
                lists[position].push_back(symbol);
            }
        }
    });
    link.symbols.forEach([&](Symbol& symbol)
    {
        if (symbol.file == nullptr && isListed(symbol))
        {
            lists.back().push_back(&symbol);
        }
    });
    std::ranges::sort(lists.back(), {}, &Symbol::name);
    for (const std::vector<Symbol*>& list : lists)
    {
        link.listedSymbols.insert(link.listedSymbols.end(), list.begin(), list.end());
    }
}

void reserveEntries(Link& link)
{
    AddressTable& table = *link.addresses;
    for (Symbol* const symbol : link.listedSymbols)
    {
        symbol->entries = static_cast<std::uint32_t>(link.symbolEntries.size());
        SymbolEntries& entries = link.symbolEntries.emplace_back();
        const std::uint32_t needs = symbol->needs.load(std::memory_order_relaxed);
        const bool isFixed = symbol->isIndirect() || (needs & need::FixedJump) != 0;
        if ((needs & need::Address) != 0)
        {
            entries.address = table.reserve(1);
        }
        if ((needs & (need::Jump | need::JumpTarget)) != 0)
        {
            // If the jump is the address that everyone sees, it needs to know the real one.
            entries.jumpTarget = isFixed || entries.address == SymbolEntries::none
                                     ? table.reserve(1)
                                     : entries.address;
        }
        if ((needs & need::Jump) != 0)
        {
            entries.jump = static_cast<std::uint32_t>(link.jumps->symbols.size());
            link.jumps->symbols.push_back(symbol);
        }
        if ((needs & need::ThreadOffset) != 0)
        {
            entries.threadOffset = table.reserve(1);
        }
        if ((needs & need::ThreadPair) != 0)
        {
            entries.threadPair = table.reserve(2);
        }
        if ((needs & need::ThreadCall) != 0)
        {
            entries.threadCall = table.reserve(2);
        }
        symbol->isDynamic = link.needsDynamicSection() &&
                            (symbol->isExported || symbol->isCopied() || symbol->isImported);
    }
    if (link.usesModuleEntry)
    {
        table.moduleEntry = table.reserve(2);
    }
    const Symbol* const start = link.symbols.find("_GLOBAL_OFFSET_TABLE_");
    if (table.size == 0 && start != nullptr && start->isLinkerDefined)
    {
        table.reserve(1);
    }
}

void countDynamicRelocations(Link& link)
{
    DynamicRelocations& dynamic = *link.dynamicRelocations;
    for (const TableEntry& entry : link.addresses->entries(link))
    {
        dynamic.relativeCount += entry.kind == TableEntry::Kind::Relative ? 1 : 0;
        dynamic.symbolicCount += entry.kind == TableEntry::Kind::Symbolic ? 1 : 0;
        dynamic.indirectCount += entry.kind == TableEntry::Kind::Indirect ? 1 : 0;
    }
    dynamic.symbolicCount += link.copies->symbols.size() + link.readOnlyCopies->symbols.size();
    // The entries of the tables come first in each part.
    std::uint64_t relative = dynamic.relativeCount;
    std::uint64_t symbolic = dynamic.symbolicCount;
    for (const std::unique_ptr<ObjectFile>& object : link.objects)
    {
        for (InputSection& section : object->sections)
        {
            section.firstRelative = relative;
            section.firstSymbolic = symbolic;
            relative += section.relativeCount;
            symbolic += section.symbolicCount;
        }
    }
    dynamic.relativeCount = relative;
    dynamic.symbolicCount = symbolic;
    link.forEachObject([&](ObjectFile& file)
    {
        for (InputSection& section : file.sections)
        {
            section.firstSymbolic += dynamic.relativeCount;
        }
    });
}

void addDynamicTables(Link& link)
{
    link.dynamicNames = link.addChunk<DynamicNames>();
    link.dynamicSymbols = link.addChunk<DynamicSymbols>();
    link.symbolHashes = link.addChunk<SymbolHashes>();
    link.versionDefinitions = link.addChunk<VersionDefinitions>();
    link.versionNeeds = link.addChunk<VersionNeeds>();
    link.symbolVersions = link.addChunk<SymbolVersions>();
    link.dynamicSection = link.addChunk<DynamicSection>();
    link.dynamicSymbols->finish(link);
}

} // namespace

void addTables(Link& link)
{
    link.forEachObject([&](ObjectFile& file) { scanFile(link, file); });
    if (link.problems.any())
    {
        return;
    }
    link.addresses = link.addChunk<AddressTable>();
    link.jumps = link.addChunk<JumpTable>();
    link.copies = link.addChunk<CopiedData>(false);
    link.readOnlyCopies = link.addChunk<CopiedData>(true);
    link.dynamicRelocations = link.addChunk<DynamicRelocations>();
    link.jumps->entrySize = link.machine.jumpSize;
    reserveCopies(link);
    listSymbols(link);
    reserveEntries(link);
    if (link.needsDynamicSection())
    {
        addDynamicTables(link);
    }
    countDynamicRelocations(link);
    if (!link.options.interpreter.empty() && !link.isShared())
    {
        link.addChunk<InterpreterPath>();
    }
    if (link.options.hasUnwindTable)
    {
        link.unwindTable = link.addChunk<UnwindTable>();
    }
    if (link.options.hasBuildId)
    {
        link.buildId = link.addChunk<BuildId>();
    }
    if (link.options.strip < StripKind::Symbols)
    {
        auto* const names = link.addChunk<NameSection>(".strtab");
        link.debugSymbols = link.addChunk<DebugSymbols>(*names);
    }
}

} // namespace blitz::link
