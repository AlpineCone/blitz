#include "blitz/link/link.hpp"

#include "base/mappedFile.hpp"
#include "blitz/base/functionRef.hpp"
#include "blitz/object/elf.hpp"
#include "link/inputs.hpp"
#include "link/state.hpp"

#include <format>
#include <utility>

namespace blitz::link
{
namespace
{

// Runs everything on the calling thread.
class CallingThread final : public Executor
{
public:
    [[nodiscard]] std::size_t workerCount() const override { return 0; }

    void submit(Job job) override { job(); }
};

void readFiles(Link& link)
{
    link.inParallel(link.objects.size() + link.libraries.size(), [&](std::size_t index)
    {
        if (index < link.objects.size())
        {
            link.objects[index]->readSymbols(link.problems, link.symbols, link.machine.number);
        }
        else
        {
            link.libraries[index - link.objects.size()]->read(link.problems, link.symbols,
                                                              link.machine.number);
        }
    });
}

// The same library can have several paths.
void dropRepeatedLibraries(Link& link)
{
    std::map<std::string, SharedFile*> known;
    link.dropLibraries([&](SharedFile& library)
    {
        const auto [first, isNew] = known.try_emplace(library.libraryName, &library);
        if (!isNew && library.isAlive)
        {
            first->second->isAlive = true;
        }
        return !isNew;
    });
}

void checkEntry(Link& link)
{
    if (link.isShared())
    {
        return;
    }
    const Symbol* const entry = link.symbols.find(link.options.entry);
    if (entry == nullptr || !entry->isDefined())
    {
        link.problems.add(
            std::format("nothing defines `{}`, where the program starts", link.options.entry));
    }
}

// Returns false after a problem.
bool run(Link& link)
{
    const auto isFine = [&] { return !link.problems.any(); };
    readFiles(link);
    if (!isFine())
    {
        return false;
    }
    dropRepeatedLibraries(link);
    resolveSymbols(link);
    if (!isFine())
    {
        return false;
    }
    checkEntry(link);
    dropUnused(link);
    placeSections(link);
    defineLinkerSymbols(link);
    addTables(link);
    if (!isFine())
    {
        return false;
    }
    assignAddresses(link);
    assignLinkerSymbols(link);
    return isFine();
}

// `allocate` returns the memory for the file, or nothing if that fails.
bool linkInto(std::span<const LinkInput> inputs, const LinkOptions& options,
              Diagnostics& diagnostics,
              FunctionRef<std::span<std::uint8_t>(std::uint64_t)> allocate)
{
    CallingThread callingThread;
    Link state(options, x86Machine(),
               options.executor != nullptr ? *options.executor : callingThread);
    InputCollector collector(state);
    for (const LinkInput& input : inputs)
    {
        collector.add(input);
    }
    if (!options.versionScript.empty())
    {
        auto script = parseVersionScript(options.versionScript);
        if (!script)
        {
            state.problems.add(script.error());
        }
        else
        {
            state.versionScript = std::move(*script);
        }
    }
    // The names have to be in the table, even if no file mentions them.
    for (const std::string& name : options.neededSymbols)
    {
        state.symbols.intern(name);
    }
    if (!state.problems.any() && run(state))
    {
        state.output = allocate(state.fileSize);
        if (state.output.empty())
        {
            return false;
        }
        writeFile(state);
    }
    const bool isFine = !state.problems.any();
    state.problems.report(diagnostics);
    return isFine;
}

} // namespace

std::optional<std::vector<std::uint8_t>> link(std::span<const LinkInput> inputs,
                                              const LinkOptions& options, Diagnostics& diagnostics)
{
    std::vector<std::uint8_t> file;
    const bool isFine = linkInto(inputs, options, diagnostics, [&](std::uint64_t size)
    {
        file.resize(size);
        return std::span(file);
    });
    return isFine ? std::optional(std::move(file)) : std::nullopt;
}

bool linkToFile(std::span<const LinkInput> inputs, const LinkOptions& options,
                const std::string& path, Diagnostics& diagnostics)
{
    std::optional<MappedOutput> file;
    const bool isFine = linkInto(inputs, options, diagnostics, [&](std::uint64_t size)
    {
        file = MappedOutput::create(path, size);
        return file ? file->bytes() : std::span<std::uint8_t>();
    });
    if (diagnostics.hasErrors())
    {
        return false;
    }
    if (!isFine || !file || !file->finish(/*isProgram=*/true))
    {
        diagnostics.error({}, std::format("cannot write {}", path));
        return false;
    }
    return true;
}

std::optional<std::vector<std::uint8_t>> link(std::span<const object::Object> objects,
                                              const LinkOptions& options, Diagnostics& diagnostics)
{
    std::vector<Result<std::vector<std::uint8_t>>> files(objects.size());
    CallingThread callingThread;
    parallelFor(options.executor != nullptr ? *options.executor : callingThread, objects.size(),
                [&](std::size_t index) { files[index] = object::writeElf(objects[index]); });
    std::vector<LinkInput> inputs;
    for (std::size_t index = 0; index < files.size(); ++index)
    {
        if (!files[index])
        {
            diagnostics.error({}, files[index].error().message);
            return std::nullopt;
        }
        inputs.push_back({.name = std::format("object {}", index + 1), .content = *files[index]});
    }
    return link(inputs, options, diagnostics);
}

} // namespace blitz::link
