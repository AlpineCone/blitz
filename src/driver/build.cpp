#include "blitz/driver/build.hpp"

#include "backend/x86/startup.hpp"
#include "blitz/codegen/compile.hpp"
#include "blitz/hil/lower.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "blitz/link/link.hpp"
#include "blitz/object/elf.hpp"
#include "driver/runtimeLibrary.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace blitz
{
namespace
{

using object::Object;

// The names that an object uses without defining them.
std::set<std::string_view> missingNames(const Object& object)
{
    std::set<std::string_view> names;
    for (const object::SectionData& section : object.sections)
    {
        for (const object::Relocation& relocation : section.relocations)
        {
            const object::SymbolData& symbol = object.symbols[relocation.symbol.index()];
            if (!symbol.isDefined())
            {
                names.insert(symbol.name);
            }
        }
    }
    return names;
}

Object compileLibrary(const Target& target, const codegen::CompileOptions& options)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("the library of Blitz", std::string(LinuxLibrary));
    Diagnostics diagnostics;
    const std::unique_ptr<lil::Module> module = lil::parse(sources, file, diagnostics, target);
    std::optional<Object> result;
    if (module != nullptr && lil::verify(*module, diagnostics))
    {
        result = codegen::compile(*module, diagnostics, options);
    }
    if (!result)
    {
        fatalError(formatDiagnostic(diagnostics.take().at(0), sources));
    }
    return std::move(*result);
}

} // namespace

std::optional<std::vector<std::uint8_t>>
buildObject(const lil::Module& module, Diagnostics& diagnostics, const BuildOptions& options)
{
    if (module.target().objectFormat() != ObjectFormat::Elf)
    {
        diagnostics.error({}, std::format("object files for {} are not supported yet",
                                          module.target().toString()));
        return std::nullopt;
    }
    const std::optional<Object> object = compileComplete(
        module, diagnostics, {.features = options.features, .executor = options.executor});
    if (!object)
    {
        return std::nullopt;
    }
    Result<std::vector<std::uint8_t>> file = object::writeElf(*object);
    if (!file)
    {
        diagnostics.error({}, file.error().message);
        return std::nullopt;
    }
    return std::move(*file);
}

std::optional<std::vector<std::uint8_t>>
buildExecutable(const lil::Module& module, Diagnostics& diagnostics, const BuildOptions& options)
{
    const Target& target = module.target();
    if (target.arch != Arch::X86_64 || target.os != Os::Linux)
    {
        diagnostics.error(
            {}, std::format("executables for {} are not supported yet", target.toString()));
        return std::nullopt;
    }
    const codegen::CompileOptions compileOptions{
        .features = options.features, .hasOwnSections = true, .executor = options.executor};
    std::optional<Object> program = compileComplete(module, diagnostics, compileOptions);
    if (!program)
    {
        return std::nullopt;
    }
    const std::set<std::string_view> missing = missingNames(*program);
    const bool hasThreadLocals =
        std::ranges::any_of(program->symbols, [](const object::SymbolData& symbol)
    { return symbol.kind == object::SymbolKind::ThreadLocal; });
    std::vector<Object> objects;
    objects.push_back(std::move(*program));
    objects.push_back(x86::makeLinuxStartup(target, hasThreadLocals || !options.inputs.empty()));
    const std::size_t required = objects.size();
    if (!missing.empty() || !options.inputs.empty())
    {
        objects.push_back(x86::makeLinuxSystemCall(target));
        objects.push_back(compileLibrary(target, compileOptions));
    }
    std::vector<std::vector<std::uint8_t>> files;
    for (const Object& object : objects)
    {
        Result<std::vector<std::uint8_t>> file = object::writeElf(object);
        if (!file)
        {
            diagnostics.error({}, file.error().message);
            return std::nullopt;
        }
        files.push_back(std::move(*file));
    }
    constexpr std::array<std::string_view, 4> names = {"the program", "the startup code",
                                                       "the system calls", "the library of Blitz"};
    std::vector<link::LinkInput> inputs(options.inputs.begin(), options.inputs.end());
    for (std::size_t index = 0; index < files.size(); ++index)
    {
        // The own files come first, but functions of the library are only the last choice.
        inputs.insert(index < required ? inputs.begin() + static_cast<std::ptrdiff_t>(index)
                                       : inputs.end(),
                      {.name = std::string(names[index]),
                       .content = files[index],
                       .isOptional = index >= required});
    }
    return link::link(inputs,
                      {.strip = options.strip ? link::StripKind::All : link::StripKind::None,
                       .dropsUnused = true,
                       .hasUnwindTable = false,
                       .executor = options.executor},
                      diagnostics);
}

std::optional<std::vector<std::uint8_t>>
buildObject(const hil::Module& module, Diagnostics& diagnostics, const BuildOptions& options)
{
    const std::unique_ptr<lil::Module> lowered = hil::verifyAndLower(module, diagnostics);
    return lowered != nullptr ? buildObject(*lowered, diagnostics, options) : std::nullopt;
}

std::optional<std::vector<std::uint8_t>>
buildExecutable(const hil::Module& module, Diagnostics& diagnostics, const BuildOptions& options)
{
    const std::unique_ptr<lil::Module> lowered = hil::verifyAndLower(module, diagnostics);
    return lowered != nullptr ? buildExecutable(*lowered, diagnostics, options) : std::nullopt;
}

} // namespace blitz
