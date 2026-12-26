#include "hil/moduleLowering.hpp"

#include "base/deepStack.hpp"
#include "blitz/hil/lower.hpp"
#include "blitz/hil/verifier.hpp"
#include "hil/functionLowering.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace blitz::hil
{

ModuleLowering::ModuleLowering(const Module& source, const std::vector<InitialValue>& values,
                               Diagnostics& sink)
    : module(source), result(std::make_unique<lil::Module>(source.target)), shapes(source),
      diagnostics(sink), initialValues(values), symbols(source.symbolCount()),
      addressTaken(source.symbolCount())
{
    findAddressTaken();
}

void ModuleLowering::unsupported(SourceLocation location, std::string_view what)
{
    diagnostics.error(location, std::format("{} is not supported yet", what));
}

void ModuleLowering::findAddressTaken()
{
    const auto visit = [&](auto&& self, const Body& body, Node node) -> void
    {
        const auto children = body.children(node);
        const bool isCall = body.kind(node) == NodeKind::Call;
        for (std::size_t index = 0; index < children.size(); ++index)
        {
            const bool isCallee =
                isCall && index == 0 && body.kind(children[0]) == NodeKind::Function;
            if (!isCallee)
            {
                self(self, body, children[index]);
            }
        }
        if (body.kind(node) == NodeKind::Function)
        {
            addressTaken[body.symbol(node).index()] = true;
        }
    };
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Function* function = module.function(Symbol(index));
        const Body& body =
            function != nullptr ? function->body : module.global(Symbol(index))->body;
        if (body.root.isValid())
        {
            visit(visit, body, body.root);
        }
    }
}

bool ModuleLowering::usesC(Symbol function) const
{
    const SymbolInfo& info = module.info(function);
    return info.isExtern || info.linkage != Linkage::Internal || addressTaken[function.index()];
}

void ModuleLowering::declareGlobal(Symbol symbol, bool isEvaluation)
{
    const Global& global = *module.global(symbol);
    const SymbolInfo& info = module.info(symbol);
    const Shape& shape = shapes.of(global.type);
    lil::Global made = {.isConst = global.isConst && !isEvaluation,
                        .isThreadLocal = global.isThreadLocal,
                        .isDeclaration = info.isExtern};
    if (!info.isExtern)
    {
        made.bytes = initialValues[symbol.index()].bytes;
        made.zeroTail = shape.size - made.bytes.size();
    }
    const lil::Symbol handle =
        result->addGlobal(module.name(symbol), std::move(made), info.linkage);
    result->info(handle).alignment =
        std::max(info.alignment, static_cast<std::uint32_t>(shape.alignment));
    symbols[symbol.index()] = handle;
}

void ModuleLowering::declareSymbols(bool isEvaluation)
{
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Symbol symbol(index);
        const SymbolInfo& info = module.info(symbol);
        if (const Function* function = module.function(symbol))
        {
            const CallInterface plan = makeInterface(module, shapes, function->type, usesC(symbol));
            if (plan.problem)
            {
                unsupported(info.location, *plan.problem);
            }
            lil::Function& made =
                result->addFunction(module.name(symbol), plan.signature, info.linkage);
            made.inlineHint = function->inlineHint;
            made.isCold = function->isCold;
            symbols[index] = made.symbol();
            result->info(made.symbol()).alignment = info.alignment;
        }
        else
        {
            declareGlobal(symbol, isEvaluation);
        }
        lil::SymbolInfo& made = result->info(symbols[index]);
        made.visibility = info.visibility;
        if (info.section.isValid())
        {
            result->setSection(symbols[index], module.text(info.section));
        }
    }
    // Addresses can refer to all symbols, so they come last.
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        for (const InitialAddress& address : initialValues[index].addresses)
        {
            const lil::Symbol target = std::holds_alternative<Symbol>(address.target)
                                           ? symbolOf(std::get<Symbol>(address.target))
                                           : textSymbol(std::get<Name>(address.target));
            result->global(symbols[index])
                ->addresses.push_back(
                    {.offset = address.offset, .symbol = target, .addend = address.addend});
        }
    }
}

lil::Symbol ModuleLowering::textSymbol(Name content)
{
    if (const lil::Symbol* known = texts.find(content))
    {
        return *known;
    }
    const std::string_view text = module.text(content);
    lil::Global global = {.isConst = true, .bytes = {text.begin(), text.end()}, .zeroTail = 1};
    std::size_t number = texts.size();
    std::string name;
    do
    {
        name = std::format("text.{}", number++);
    }
    while (result->find(name).isValid());
    const lil::Symbol symbol = result->addGlobal(name, std::move(global));
    result->info(symbol).alignment = 1;
    texts.insert(content, symbol);
    return symbol;
}

void ModuleLowering::lowerFunction(Symbol symbol)
{
    const Function& function = *module.function(symbol);
    const CallInterface plan = makeInterface(module, shapes, function.type, usesC(symbol));
    if (function.body.root.isValid() && !plan.problem)
    {
        FunctionLowering(*this, function.body, *result->function(symbolOf(symbol)))
            .lowerFunction(function.type, plan);
    }
}

lil::Symbol ModuleLowering::addInitializer(Symbol symbol)
{
    const Global& global = *module.global(symbol);
    std::string name = std::format("initialize.{}", module.name(symbol));
    while (result->find(name).isValid())
    {
        name += '.';
    }
    lil::Function& function =
        result->addFunction(name, lil::Signature{.convention = lil::CallingConvention::Auto});
    const lil::Symbol target = symbolOf(symbol);
    FunctionLowering(*this, global.body, function)
        .lowerInitializer(global.type, function.address(target));
    return function.symbol();
}

namespace
{

std::unique_ptr<lil::Module> lowerSymbols(const Module& module, Diagnostics& diagnostics,
                                          const LowerOptions& options)
{
    const std::size_t errors = diagnostics.errorCount();
    const auto values = computeInitialValues(module, options.stepLimit, diagnostics);
    if (!values)
    {
        return nullptr;
    }
    ModuleLowering lowering(module, *values, diagnostics);
    lowering.declareSymbols(false);
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        if (module.function(Symbol(index)) != nullptr)
        {
            lowering.lowerFunction(Symbol(index));
        }
    }
    return diagnostics.errorCount() == errors ? std::move(lowering.result) : nullptr;
}

} // namespace

std::unique_ptr<lil::Module> lower(const Module& module, Diagnostics& diagnostics,
                                   const LowerOptions& options)
{
    std::unique_ptr<lil::Module> result;
    runNested(module.depth(), [&] { result = lowerSymbols(module, diagnostics, options); });
    return result;
}

std::unique_ptr<lil::Module> verifyAndLower(const Module& module, Diagnostics& diagnostics,
                                            const LowerOptions& options)
{
    return verify(module, diagnostics) ? lower(module, diagnostics, options) : nullptr;
}

} // namespace blitz::hil
