#include "blitz/hil/lower.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/hil/text.hpp"
#include "codegen/runtimeFunctions.hpp"
#include "driver/runtimeLibrary.hpp"
#include "object/merge.hpp"
#include "runtime/library.hpp"

#include <algorithm>
#include <memory>
#include <string>

namespace blitz
{
namespace
{

using object::Object;

constexpr std::string_view RuntimePrefix = "__blitz_";
constexpr std::string_view PrivatePrefix = "__blitz_private_";

bool isNumberFunction(std::string_view name)
{
    if (!name.starts_with(RuntimePrefix))
    {
        return false;
    }
    for (std::size_t index = 0; index < codegen::RuntimeFunctionCount; ++index)
    {
        if (name == codegen::runtimeName(static_cast<codegen::RuntimeFunction>(index)))
        {
            return true;
        }
    }
    return false;
}

Object compileNumbers(const Target& target, const codegen::CompileOptions& options)
{
    SourceManager sources;
    const SourceFile file =
        sources.addFile("numbers.hil", std::string(IntegerLibrary).append(FloatLibrary));
    Diagnostics diagnostics;
    const std::unique_ptr<hil::Module> source = hil::parse(sources, file, target, diagnostics);
    const std::unique_ptr<lil::Module> module =
        source != nullptr ? hil::verifyAndLower(*source, diagnostics) : nullptr;
    std::optional<Object> result;
    if (module != nullptr)
    {
        // Every object can bring its own copy, and the linker keeps one.
        for (std::size_t index = 0; index < module->symbolCount(); ++index)
        {
            lil::SymbolInfo& info = module->info(lil::Symbol(index));
            info.linkage = lil::Linkage::Once;
            info.visibility = lil::Visibility::Hidden;
        }
        result = codegen::compile(*module, diagnostics, options);
    }
    if (!result)
    {
        fatalError(formatDiagnostic(diagnostics.take().at(0), sources));
    }
    for (object::SymbolData& symbol : result->symbols)
    {
        // Functions that only the library uses must not meet others of the same name, such as
        // `multiply` and `__blitz_multiply`.
        if (!symbol.name.starts_with(RuntimePrefix))
        {
            symbol.name = std::string(PrivatePrefix) + symbol.name;
        }
    }
    return std::move(*result);
}

} // namespace

std::optional<Object> compileComplete(const lil::Module& module, Diagnostics& diagnostics,
                                      const codegen::CompileOptions& options)
{
    std::optional<Object> object = codegen::compile(module, diagnostics, options);
    if (object && std::ranges::any_of(object->symbols, [](const object::SymbolData& symbol)
    { return !symbol.isDefined() && isNumberFunction(symbol.name); }))
    {
        object::mergeMissing(*object, compileNumbers(module.target(), options));
    }
    return object;
}

} // namespace blitz
