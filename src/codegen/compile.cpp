#include "blitz/codegen/compile.hpp"

#include "blitz/lil/controlFlow.hpp"
#include "codegen/backend.hpp"
#include "codegen/legalize.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace blitz::codegen
{
namespace
{

using object::SectionKind;

constexpr std::uint64_t FunctionAlignment = 16;

// Collects the functions and globals of a module in an object.
class ObjectBuilder
{
public:
    // `declarations` also has the runtime functions behind the symbols of the module, if there
    // are any.
    ObjectBuilder(const lil::Module& source, const lil::Module* declarations,
                  bool separatesSections)
        : module(source), extended(declarations), hasOwnSections(separatesSections),
          result{.target = source.target()}
    {
        // The symbols keep their numbers.
        for (std::size_t index = 0; index < module.symbolCount(); ++index)
        {
            addSymbol(lil::Symbol(index));
        }
    }

    void addFunction(lil::Symbol symbol, FunctionCode&& code)
    {
        const std::uint64_t alignment =
            std::max<std::uint64_t>(module.info(symbol).alignment, FunctionAlignment);
        const object::Section section = sectionFor(symbol, SectionKind::Code, ".text", alignment);
        object::SectionData& data = result.sections[section.index()];
        data.bytes.resize(alignTo(data.bytes.size(), alignment), paddingByte(module.target().arch));
        const std::uint64_t start = data.bytes.size();
        define(symbol, section, start, code.bytes.size());
        data.bytes.insert(data.bytes.end(), code.bytes.begin(), code.bytes.end());
        for (object::Relocation& relocation : code.relocations)
        {
            relocation.offset += start;
            relocation.symbol = finalSymbol(relocation.symbol);
            data.relocations.push_back(relocation);
        }
    }

    void addGlobal(lil::Symbol symbol, const lil::Global& global)
    {
        const bool isZero = global.bytes.empty() && global.addresses.empty();
        SectionKind kind = SectionKind::Data;
        std::string_view name = isZero ? ".bss" : ".data";
        if (global.isThreadLocal)
        {
            kind = SectionKind::ThreadData;
            name = isZero ? ".tbss" : ".tdata";
        }
        else if (global.isConst)
        {
            const bool hasAddresses = !global.addresses.empty();
            kind = hasAddresses ? SectionKind::RelocatedReadOnly : SectionKind::ReadOnly;
            name = hasAddresses ? ".data.rel.ro" : ".rodata";
        }
        std::uint64_t alignment = module.info(symbol).alignment;
        if (alignment == 0)
        {
            alignment = std::bit_ceil(std::clamp<std::uint64_t>(global.size(), 1, 16));
        }
        const object::Section section = sectionFor(symbol, kind, name, alignment);
        object::SectionData& data = result.sections[section.index()];
        const std::uint64_t start = alignTo(data.size(), alignment);
        define(symbol, section, start, global.size());
        if (isZero)
        {
            data.zeroTail = start + global.size() - data.bytes.size();
            return;
        }
        data.zeroTail = 0;
        data.bytes.resize(start);
        data.bytes.insert(data.bytes.end(), global.bytes.begin(), global.bytes.end());
        // A constant keeps its zeros in the file, and so does everything before other data.
        data.zeroTail = global.zeroTail;
        for (const lil::AddressItem& item : global.addresses)
        {
            data.relocations.push_back({.offset = start + item.offset,
                                        .addend = item.addend,
                                        .symbol = object::Symbol(item.symbol.index()),
                                        .kind = object::RelocationKind::Absolute64});
        }
    }

    object::Object take() { return std::move(result); }

private:
    void addSymbol(lil::Symbol symbol)
    {
        const lil::SymbolInfo& info = module.info(symbol);
        const lil::Global* global = module.global(symbol);
        object::SymbolData data{.name = std::string(module.name(symbol))};
        data.kind = global == nullptr       ? object::SymbolKind::Function
                    : global->isThreadLocal ? object::SymbolKind::ThreadLocal
                                            : object::SymbolKind::Data;
        switch (info.linkage)
        {
        case lil::Linkage::Internal:
            data.binding = object::Binding::Local;
            break;
        case lil::Linkage::Export:
            data.binding = object::Binding::Global;
            break;
        case lil::Linkage::Weak:
        case lil::Linkage::Once:
            data.binding = object::Binding::Weak;
            break;
        }
        data.visibility =
            info.visibility == lil::Visibility::Hidden      ? object::SymbolVisibility::Hidden
            : info.visibility == lil::Visibility::Protected ? object::SymbolVisibility::Protected
                                                            : object::SymbolVisibility::Default;
        result.symbols.push_back(std::move(data));
    }

    // Adds the runtime functions that are really used.
    object::Symbol finalSymbol(object::Symbol symbol)
    {
        if (symbol.index() < module.symbolCount())
        {
            return symbol;
        }
        const std::size_t number = symbol.index() - module.symbolCount();
        runtimeSymbols.resize(std::max(runtimeSymbols.size(), number + 1));
        if (!runtimeSymbols[number].isValid())
        {
            runtimeSymbols[number] = object::Symbol(result.symbols.size());
            result.symbols.push_back(
                {.name = std::string(extended->name(lil::Symbol(symbol.index()))),
                 .binding = object::Binding::Global,
                 .kind = object::SymbolKind::Function});
        }
        return runtimeSymbols[number];
    }

    void define(lil::Symbol symbol, object::Section section, std::uint64_t offset,
                std::uint64_t size)
    {
        object::SymbolData& data = result.symbols[symbol.index()];
        data.section = section;
        data.offset = offset;
        data.size = size;
    }

    // The section where the symbol goes. A symbol that may exist several times gets its own.
    object::Section sectionFor(lil::Symbol symbol, SectionKind kind, std::string_view usualName,
                               std::uint64_t alignment)
    {
        const lil::SymbolInfo& info = module.info(symbol);
        const std::string_view name =
            info.section.isValid() ? module.text(info.section) : usualName;
        const bool isOnce = info.linkage == lil::Linkage::Once;
        const bool isOwn = isOnce || (hasOwnSections && !info.section.isValid());
        if (!isOwn)
        {
            const auto [known, isNew] = sharedSections.try_emplace(
                {kind, std::string(name)}, object::Section(result.sections.size()));
            if (!isNew)
            {
                object::SectionData& section = result.sections[known->second.index()];
                section.alignment = std::max(section.alignment, alignment);
                return known->second;
            }
        }
        object::SectionData& section = result.sections.emplace_back();
        section.name = isOwn ? std::format("{}.{}", name, module.name(symbol)) : std::string(name);
        section.kind = kind;
        section.alignment = alignment;
        if (isOnce)
        {
            section.group = object::Symbol(symbol.index());
        }
        return object::Section(result.sections.size() - 1);
    }

    const lil::Module& module;
    const lil::Module* extended;
    bool hasOwnSections;
    object::Object result;
    std::vector<object::Symbol> runtimeSymbols;
    std::map<std::pair<SectionKind, std::string>, object::Section> sharedSections;
};

// Generates code for one function after the other. Prepares the module for functions that have
// to be rewritten when the first one appears.
class ModuleGenerator
{
public:
    ModuleGenerator(const lil::Module& source, const CpuFeatures& cpu)
        : module(source), features(cpu)
    {}

    // Called from any thread, each with its own generator.
    FunctionCode generate(FunctionGenerator& generator, lil::Symbol symbol)
    {
        const lil::Function& function = *module.function(symbol);
        if (!Legalizer::isNeeded(function, features))
        {
            return generator.generate(function);
        }
        std::call_once(prepared,
                       [&] { legalizer = std::make_unique<Legalizer>(module, features); });
        std::optional<lil::Function> placed;
        if (function.hasFloating())
        {
            lil::placeFloating(placed.emplace(function));
        }
        Legalizer::Legalized legalized = legalizer->legalize(placed ? *placed : function);
        if (!legalized.errors.empty())
        {
            return {.errors = std::move(legalized.errors)};
        }
        FunctionCode code = generator.generate(legalized.function);
        for (GenerateError& error : code.errors)
        {
            // The caller only knows the original function.
            error.location = error.instruction.isValid()
                                 ? legalized.function.location(error.instruction)
                                 : SourceLocation();
            error.instruction = {};
        }
        return code;
    }

    [[nodiscard]] const lil::Module* declarations() const
    {
        return legalizer ? &legalizer->module() : nullptr;
    }

private:
    const lil::Module& module;
    const CpuFeatures& features;
    std::once_flag prepared;
    std::unique_ptr<Legalizer> legalizer;
};

} // namespace

std::optional<object::Object> compile(const lil::Module& module, Diagnostics& diagnostics,
                                      const CompileOptions& options)
{
    const CpuFeatures features = options.features.value_or(CpuFeatures(module.target().arch));
    check(features.arch() == module.target().arch, "the features belong to another architecture");
    if (createFastGenerator(features) == nullptr)
    {
        diagnostics.error({}, std::format("there is no code generator for {} yet",
                                          archName(module.target().arch)));
        return std::nullopt;
    }

    std::vector<lil::Symbol> functions;
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const lil::Function* function = module.function(lil::Symbol(index));
        if (function != nullptr && !function->isDeclaration())
        {
            functions.emplace_back(index);
        }
    }
    std::vector<FunctionCode> codes(functions.size());
    ModuleGenerator work(module, features);
    const auto generateRange = [&](std::size_t first, std::size_t end)
    {
        const std::unique_ptr<FunctionGenerator> generator = createFastGenerator(features);
        for (std::size_t index = first; index < end; ++index)
        {
            codes[index] = work.generate(*generator, functions[index]);
        }
    };
    if (options.executor == nullptr)
    {
        generateRange(0, functions.size());
    }
    else
    {
        // Small enough that threads finish together, and large enough to share a generator.
        constexpr std::size_t batchSize = 32;
        parallelFor(*options.executor, (functions.size() + batchSize - 1) / batchSize,
                    [&](std::size_t batch)
        { generateRange(batch * batchSize, std::min((batch + 1) * batchSize, functions.size())); });
    }

    bool isComplete = true;
    for (std::size_t index = 0; index < functions.size(); ++index)
    {
        const lil::Function& function = *module.function(functions[index]);
        for (const GenerateError& error : codes[index].errors)
        {
            isComplete = false;
            const SourceLocation location =
                error.instruction.isValid() ? function.location(error.instruction) : error.location;
            diagnostics.error(location, std::format("in `@{}`: {}", module.name(functions[index]),
                                                    error.message));
        }
    }
    if (!isComplete)
    {
        return std::nullopt;
    }
    ObjectBuilder builder(module, work.declarations(), options.hasOwnSections);
    for (std::size_t index = 0; index < functions.size(); ++index)
    {
        builder.addFunction(functions[index], std::move(codes[index]));
    }
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const lil::Global* global = module.global(lil::Symbol(index));
        if (global != nullptr && !global->isDeclaration)
        {
            builder.addGlobal(lil::Symbol(index), *global);
        }
    }
    return builder.take();
}

} // namespace blitz::codegen
