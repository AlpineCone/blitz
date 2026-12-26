#include "link/state.hpp"

#include <algorithm>
#include <format>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace blitz::link
{
namespace
{

using elf::SymbolBinding;
using elf::SymbolEntry;

// How strongly a file defines a symbol. Smaller numbers win, and then the earlier file.
enum class Strength : std::uint8_t
{
    Strong,
    Weak,
    Common,
    Library, // From a shared library, or an archive member that is not used yet.
    WeakLibrary,
    LibraryCommon
};

[[nodiscard]] std::uint64_t rankOf(const InputFile& file, const SymbolEntry& entry, bool isOptional)
{
    const bool isCommon = entry.section == elf::CommonSection && !file.isShared;
    const bool isWeak = entry.binding() == SymbolBinding::Weak;
    const Strength strength = isOptional ? (isCommon ? Strength::LibraryCommon
                                            : isWeak ? Strength::WeakLibrary
                                                     : Strength::Library)
                                         : (isCommon ? Strength::Common
                                            : isWeak ? Strength::Weak
                                                     : Strength::Strong);
    return std::uint64_t{std::to_underlying(strength)} << 32 | file.number;
}

[[nodiscard]] bool isStrong(const Symbol& symbol)
{
    return symbol.rank >> 32 == std::to_underlying(Strength::Strong);
}

void claim(Link& link, InputFile& file, std::size_t index, bool isOptional)
{
    Symbol* const symbol = file.symbols[index];
    const SymbolEntry& entry = file.entries[index];
    if (symbol == nullptr || entry.section == elf::UndefinedSection)
    {
        return;
    }
    const std::uint64_t rank = rankOf(file, entry, isOptional);
    const std::scoped_lock lock(link.symbols.lockOf(*symbol));
    if (rank < symbol->rank)
    {
        symbol->rank = rank;
        symbol->file = &file;
        symbol->index = static_cast<std::uint32_t>(index);
    }
}

// Takes the members from archives that something needs, and notes which libraries are used.
class UsedFiles
{
public:
    explicit UsedFiles(Link& state) : link(state) {}

    void find()
    {
        addAlive(link.objects);
        addAlive(link.libraries);
        for (const std::string& name : link.options.neededSymbols)
        {
            use(link.symbols.find(name), waiting);
        }
        use(link.symbols.find(link.options.entry), waiting);
        if (link.needsDynamicSection())
        {
            use(link.symbols.find(link.options.start), waiting);
            use(link.symbols.find(link.options.finish), waiting);
        }
        // Every round looks at the files that the one before found.
        while (!waiting.empty())
        {
            const std::vector<InputFile*> current = std::exchange(waiting, {});
            link.inParallel(current.size(), [&](std::size_t index)
            {
                std::vector<InputFile*> found;
                follow(*current[index], found);
                if (!found.empty())
                {
                    const std::scoped_lock lock(mutex);
                    waiting.insert(waiting.end(), found.begin(), found.end());
                }
            });
        }
    }

private:
    template <typename File>
    void addAlive(const std::vector<std::unique_ptr<File>>& files)
    {
        for (const std::unique_ptr<File>& file : files)
        {
            if (file->isAlive)
            {
                waiting.push_back(file.get());
            }
        }
    }

    static void use(const Symbol* symbol, std::vector<InputFile*>& found)
    {
        if (symbol != nullptr && symbol->file != nullptr && !symbol->file->isAlive.exchange(true))
        {
            found.push_back(symbol->file);
        }
    }

    void follow(InputFile& file, std::vector<InputFile*>& found)
    {
        if (!file.isShared && static_cast<ObjectFile&>(file).isLazy)
        {
            static_cast<ObjectFile&>(file).readReferences(link.symbols);
        }
        for (std::size_t index = file.firstGlobal; index < file.entries.size(); ++index)
        {
            const SymbolEntry& entry = file.entries[index];
            const bool isNeeded = entry.section == elf::UndefinedSection
                                      ? entry.binding() != SymbolBinding::Weak
                                      : entry.section == elf::CommonSection;
            const Symbol* const symbol = file.symbols[index];
            // A library does not need others just because it refers to them itself.
            if (isNeeded && symbol != nullptr && symbol->file != nullptr &&
                (!file.isShared || !symbol->file->isShared))
            {
                use(symbol, found);
            }
        }
    }

    Link& link;
    std::vector<InputFile*> waiting;
    std::mutex mutex; // Protects `waiting` during a round.
};

void resolveAgain(Link& link)
{
    const auto forget = [](InputFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            Symbol* const symbol = file.symbols[index];
            // Several threads may do this for one symbol, but all of them write the same.
            if (symbol != nullptr)
            {
                std::atomic_ref(symbol->rank).store(~std::uint64_t{0}, std::memory_order_relaxed);
                std::atomic_ref(symbol->file).store(nullptr, std::memory_order_relaxed);
            }
        }
    };
    link.forEachObject(forget);
    link.inParallel(link.libraries.size(),
                    [&](std::size_t index) { forget(*link.libraries[index]); });
    std::erase_if(link.objects, [](const auto& object) { return !object->isAlive; });
    link.dropLibraries([](const SharedFile& library) { return !library.isAlive; });

    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            const InputSection* const section = file.sectionOf(index);
            const bool isDefined = section != nullptr
                                       ? section->isAlive
                                       : file.entries[index].section == elf::AbsoluteSection ||
                                             file.entries[index].section == elf::CommonSection;
            if (isDefined)
            {
                claim(link, file, index, false);
            }
        }
    });
    link.inParallel(link.libraries.size(), [&](std::size_t number)
    {
        SharedFile& file = *link.libraries[number];
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            claim(link, file, index, true);
        }
    });
}

// Keeps one of several equal groups of sections.
void dropRepeatedGroups(Link& link)
{
    link.forEachObject([](ObjectFile& file)
    {
        for (const ObjectFile::Group& group : file.groups)
        {
            std::uint32_t known = group.owner->groupOwner.load(std::memory_order_relaxed);
            while (file.number < known && !group.owner->groupOwner.compare_exchange_weak(
                                              known, file.number, std::memory_order_relaxed))
            {
            }
        }
    });
    link.forEachObject([](ObjectFile& file)
    {
        for (const ObjectFile::Group& group : file.groups)
        {
            if (group.owner->groupOwner.load(std::memory_order_relaxed) == file.number)
            {
                continue;
            }
            for (const std::uint32_t member : group.members)
            {
                if (member < file.sections.size())
                {
                    file.sections[member].isAlive = false;
                }
            }
        }
    });
}

std::string_view describe(const Symbol& symbol)
{
    return symbol.file != nullptr ? std::string_view(symbol.file->name) : "the linker";
}

void findRepeatedDefinitions(Link& link)
{
    if (link.options.allowsRepeated)
    {
        return;
    }
    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            const SymbolEntry& entry = file.entries[index];
            const Symbol& symbol = *file.symbols[index];
            if (symbol.file == &file || symbol.file == nullptr || !isStrong(symbol) ||
                entry.binding() == SymbolBinding::Weak || entry.section == elf::UndefinedSection ||
                entry.section == elf::CommonSection)
            {
                continue;
            }
            const InputSection* const section = file.sectionOf(index);
            if (section == nullptr ? entry.section == elf::AbsoluteSection : section->isAlive)
            {
                link.problems.add(file.number, index,
                                  std::format("`{}` is defined twice, in {} and in {}", symbol.name,
                                              describe(symbol), file.name));
            }
        }
    });
}

// Copies what is known about the definition into the symbol.
void fillDefinitions(Link& link)
{
    // The largest declaration decides about the size of a common variable.
    struct Common
    {
        std::uint64_t size = 0;
        std::uint64_t alignment = 1;
    };

    std::unordered_map<Symbol*, Common> commons;
    for (const std::unique_ptr<ObjectFile>& object : link.objects)
    {
        for (std::size_t index = object->firstGlobal; index < object->symbols.size(); ++index)
        {
            const SymbolEntry& entry = object->entries[index];
            if (entry.section == elf::CommonSection)
            {
                Common& common = commons[object->symbols[index]];
                common.size = std::max<std::uint64_t>(common.size, entry.size);
                common.alignment = std::max<std::uint64_t>(common.alignment, entry.value);
            }
        }
    }
    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            const SymbolEntry& entry = file.entries[index];
            Symbol& symbol = *file.symbols[index];
            if (entry.visibility() != elf::Visibility::Default)
            {
                const std::scoped_lock lock(link.symbols.lockOf(symbol));
                // Internal and hidden are stricter than protected.
                symbol.visibility = symbol.visibility == elf::Visibility::Default
                                        ? entry.visibility()
                                        : std::min(symbol.visibility, entry.visibility());
            }
            if (symbol.file != &file || symbol.index != index)
            {
                continue;
            }
            symbol.type = entry.type();
            symbol.isWeak = entry.binding() == SymbolBinding::Weak;
            symbol.section = file.sectionOf(index);
            symbol.value = entry.value;
            if (entry.section == elf::CommonSection)
            {
                const Common& common = commons.at(&symbol);
                symbol.section = &file.addCommon(common.size, common.alignment,
                                                 symbol.type == elf::SymbolType::ThreadLocal);
                symbol.value = 0;
                symbol.type = symbol.type == elf::SymbolType::ThreadLocal ? symbol.type
                                                                          : elf::SymbolType::Data;
            }
        }
        for (const auto& [index, version] : file.namedVersions)
        {
            Symbol& symbol = *file.symbols[index];
            const auto known = std::ranges::find(link.versionScript.names, version);
            if (symbol.file == &file && known != link.versionScript.names.end())
            {
                const bool isDefault = !symbol.name.contains('@');
                symbol.version =
                    static_cast<std::uint16_t>((known - link.versionScript.names.begin() + 2) |
                                               (isDefault ? 0 : elf::HiddenVersion));
            }
        }
    });
    link.inParallel(link.libraries.size(), [&](std::size_t number)
    {
        SharedFile& file = *link.libraries[number];
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            Symbol* const symbol = file.symbols[index];
            if (symbol == nullptr || symbol->file != &file || symbol->index != index)
            {
                continue;
            }
            const SymbolEntry& entry = file.entries[index];
            // To the program, it is an ordinary function that the loader finds.
            symbol->type = entry.type() == elf::SymbolType::IndirectFunction
                               ? elf::SymbolType::Function
                               : entry.type();
            symbol->isWeak = entry.binding() == SymbolBinding::Weak;
            symbol->value = 0;
        }
    });
}

// Some references name the version that the library offers by default.
void findDefaultVersions(Link& link)
{
    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            const Symbol* const symbol = file.symbols[index];
            const std::size_t mark =
                symbol->file == nullptr ? symbol->name.find('@') : std::string_view::npos;
            Symbol* const plain = mark != std::string_view::npos
                                      ? link.symbols.find(symbol->name.substr(0, mark))
                                      : nullptr;
            if (plain == nullptr || plain->file == nullptr || !plain->file->isShared)
            {
                continue;
            }
            const auto& library = static_cast<const SharedFile&>(*plain->file);
            const std::uint16_t version = library.versionOf(plain->index);
            if (version < library.versionNames.size() &&
                library.versionNames[version] == symbol->name.substr(mark + 1))
            {
                file.symbols[index] = plain;
            }
        }
    });
}

// Decides which symbols cross the border of the output.
void findBorder(Link& link)
{
    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            Symbol& symbol = *file.symbols[index];
            const SymbolEntry& entry = file.entries[index];
            if (entry.section == elf::UndefinedSection && entry.binding() != SymbolBinding::Weak)
            {
                symbol.isRequired.store(true, std::memory_order_relaxed);
            }
            const bool isVisible = symbol.visibility == elf::Visibility::Default ||
                                   symbol.visibility == elf::Visibility::Protected;
            if (symbol.file != &file || symbol.index != index || !isVisible)
            {
                continue;
            }
            if (symbol.version == elf::GlobalVersion)
            {
                symbol.version = link.versionScript.versionOf(symbol.name);
            }
            if (symbol.version == elf::LocalVersion)
            {
                continue;
            }
            symbol.isExported = link.isShared() || (link.options.exportsAll && link.hasLoader());
            symbol.isImported = link.isShared() && !link.options.bindsLocally &&
                                symbol.visibility == elf::Visibility::Default;
        }
    });
    for (const std::unique_ptr<SharedFile>& library : link.libraries)
    {
        for (std::size_t index = library->firstGlobal; index < library->symbols.size(); ++index)
        {
            Symbol* const symbol = library->symbols[index];
            if (symbol == nullptr || symbol->file == nullptr)
            {
                continue;
            }
            if (symbol->file->isShared)
            {
                symbol->isImported = true;
            }
            else if (symbol->visibility == elf::Visibility::Default ||
                     symbol->visibility == elf::Visibility::Protected)
            {
                // The library must find the definition of the program.
                symbol->isExported |= symbol->version != elf::LocalVersion;
            }
        }
    }
    // The loader may still find what a shared library leaves undefined.
    if (link.isShared())
    {
        for (const std::unique_ptr<ObjectFile>& object : link.objects)
        {
            for (std::size_t index = object->firstGlobal; index < object->symbols.size(); ++index)
            {
                Symbol& symbol = *object->symbols[index];
                symbol.isImported |= symbol.file == nullptr &&
                                     symbol.visibility == elf::Visibility::Default &&
                                     (!link.options.requiresDefined ||
                                      object->entries[index].binding() == SymbolBinding::Weak);
            }
        }
    }
}

} // namespace

void resolveSymbols(Link& link)
{
    link.forEachObject([&](ObjectFile& file)
    {
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            claim(link, file, index, !file.isAlive);
        }
    });
    link.inParallel(link.libraries.size(), [&](std::size_t number)
    {
        SharedFile& file = *link.libraries[number];
        for (std::size_t index = file.firstGlobal; index < file.symbols.size(); ++index)
        {
            claim(link, file, index, true);
        }
    });
    UsedFiles(link).find();
    // GCC marks the files that only contain its own representation with this symbol.
    const Symbol* const mark = link.symbols.find("__gnu_lto_slim");
    if (mark != nullptr && mark->file != nullptr && mark->file->isAlive)
    {
        link.problems.add(mark->file->number, 0,
                          std::format("{} was compiled with -flto, which is not supported yet",
                                      mark->file->name));
        return;
    }
    link.forEachObject([&](ObjectFile& file)
    {
        if (file.isAlive)
        {
            file.readSections(link.problems, link.symbols);
        }
    });
    if (link.problems.any())
    {
        return;
    }
    dropRepeatedGroups(link);
    resolveAgain(link);
    findRepeatedDefinitions(link);
    fillDefinitions(link);
    findDefaultVersions(link);
    findBorder(link);
    link.forEachObject([&](ObjectFile& file) { file.readUnwind(link.problems); });
}

namespace
{

[[nodiscard]] bool isRoot(const InputSection& section)
{
    using elf::SectionType;
    const std::string_view name = section.name;
    return section.type == SectionType::InitArray || section.type == SectionType::FiniArray ||
           section.type == SectionType::PreinitArray || section.type == SectionType::Note ||
           (section.flags & elf::Retained) != 0 || name.starts_with(".init") ||
           name.starts_with(".fini") || name.starts_with(".jcr") ||
           // The program can find these by their name.
           (!name.empty() && !name.starts_with('.'));
}

class UseFinder
{
public:
    explicit UseFinder(Link& state) : link(state) {}

    void run()
    {
        for (const std::string_view name :
             {std::string_view(link.options.entry), std::string_view(link.options.start),
              std::string_view(link.options.finish)})
        {
            if (const Symbol* const symbol = link.symbols.find(name))
            {
                use(*symbol);
            }
        }
        for (const std::string& name : link.options.neededSymbols)
        {
            if (const Symbol* const symbol = link.symbols.find(name))
            {
                use(*symbol);
            }
        }
        for (const std::unique_ptr<ObjectFile>& object : link.objects)
        {
            for (InputSection& section : object->sections)
            {
                const bool isFollower = (section.flags & elf::LinkOrder) != 0 &&
                                        section.linked != 0 &&
                                        section.linked < object->sections.size();
                if (isFollower && section.isAlive)
                {
                    followers.push_back(&section);
                }
                else if (section.isAlive && (!section.isLoaded() || isRoot(section)))
                {
                    use(&section);
                }
            }
            for (std::size_t index = object->firstGlobal; index < object->symbols.size(); ++index)
            {
                const Symbol& symbol = *object->symbols[index];
                if (symbol.isExported && symbol.file == object.get())
                {
                    use(symbol);
                }
            }
            for (const UnwindEntry& common : object->unwindCommons)
            {
                useAll(*object, common.relocations);
            }
        }
        followAll();
        // Some sections describe another one, and stay exactly if that one does.
        while (!followers.empty())
        {
            const auto ready = std::ranges::partition(followers, [](const InputSection* section)
            { return !section->file->sections[section->linked].isReached; });
            if (ready.empty())
            {
                break;
            }
            std::ranges::for_each(ready, [&](InputSection* section) { use(section); });
            followers.erase(ready.begin(), ready.end());
            followAll();
        }
        link.forEachObject([](ObjectFile& file)
        {
            for (InputSection& section : file.sections)
            {
                section.isAlive = section.isAlive && section.isReached;
            }
        });
    }

private:
    void followAll()
    {
        while (!waiting.empty())
        {
            const InputSection& section = *waiting.back();
            waiting.pop_back();
            if (section.isLoaded())
            {
                useAll(*section.file, section.relocations);
            }
            for (std::uint32_t index = 0; index < section.unwindCount; ++index)
            {
                const auto references =
                    section.file->unwindEntries[section.firstUnwind + index].relocations;
                // The first one refers to the function itself.
                useAll(*section.file, references.subspan(1));
            }
        }
    }

    void use(InputSection* section)
    {
        if (section != nullptr && section->isAlive && !section->isReached)
        {
            section->isReached = true;
            waiting.push_back(section);
        }
    }

    void use(const Symbol& symbol) { use(symbol.section); }

    void useAll(const ObjectFile& file, std::span<const elf::RelocationEntry> relocations)
    {
        for (const elf::RelocationEntry& relocation : relocations)
        {
            if (relocation.symbol < file.symbols.size())
            {
                use(*file.symbols[relocation.symbol]);
            }
        }
    }

    Link& link;
    std::vector<InputSection*> waiting;
    std::vector<InputSection*> followers;
};

} // namespace

void dropUnused(Link& link)
{
    if (link.options.dropsUnused)
    {
        UseFinder(link).run();
    }
    link.forEachObject([](ObjectFile& file)
    {
        for (UnwindEntry& entry : file.unwindEntries)
        {
            entry.isAlive = entry.function->isAlive;
        }
    });
}

} // namespace blitz::link
