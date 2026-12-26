#include "base/deepStack.hpp"
#include "blitz/hil/text.hpp"
#include "hil/bodyPrinter.hpp"
#include "types/names.hpp"

#include <format>
#include <string>

namespace blitz::hil
{
namespace
{

class ModulePrinter
{
public:
    explicit ModulePrinter(const Module& source) : module(source), types(source.types) {}

    std::string print()
    {
        if (!module.moduleName.empty())
        {
            output += std::format("module {};\n", quoteName(module.moduleName));
        }
        for (std::size_t index = 0; index < types.size(); ++index)
        {
            const Type type(index);
            if (types.isNamed(type) && types.isDefined(type))
            {
                separate();
                printType(type);
            }
        }
        for (std::size_t index = 0; index < module.symbolCount(); ++index)
        {
            const Symbol symbol(index);
            const bool hasBody =
                module.function(symbol) != nullptr && !module.info(symbol).isExtern;
            // Functions stand apart, and variables stand together.
            if (hasBody || !wasShort)
            {
                separate();
            }
            wasShort = !hasBody;
            printSymbol(symbol);
        }
        return std::move(output);
    }

private:
    void separate()
    {
        if (!output.empty())
        {
            output += '\n';
        }
    }

    void writeAlignment(std::uint32_t alignment)
    {
        if (alignment != 0)
        {
            output += std::format("align({}) ", alignment);
        }
    }

    void writeName(Name name) { output += quoteName(module.text(name)); }

    void printType(Type type)
    {
        const TypeKind kind = types.kind(type);
        if (kind == TypeKind::Struct || kind == TypeKind::Union)
        {
            const RecordOptions& options = types.recordOptions(type);
            writeAlignment(options.alignment);
            output += options.order == FieldOrder::Packed     ? "packed "
                      : options.order == FieldOrder::Smallest ? "reorder "
                                                              : "";
        }
        output += kind == TypeKind::Struct    ? "struct "
                  : kind == TypeKind::Union   ? "union "
                  : kind == TypeKind::Enum    ? "enum "
                  : kind == TypeKind::Variant ? "variant "
                                              : "error ";
        writeName(types.name(type));
        switch (kind)
        {
        case TypeKind::Struct:
        case TypeKind::Union:
            output += " {\n";
            for (const Field& field : types.fields(type))
            {
                output += "    ";
                writeAlignment(field.alignment);
                output += types.toString(field.type) + " ";
                writeName(field.name);
                output += ";\n";
            }
            break;
        case TypeKind::Variant:
            output += " {\n";
            for (const VariantCase& item : types.variantCases(type))
            {
                output += "    " + types.toString(item.payload) + " ";
                writeName(item.name);
                output += ";\n";
            }
            break;
        case TypeKind::Enum:
            printEnumerators(type);
            break;
        default:
            output += " {\n";
            for (const Name name : types.errors(type))
            {
                output += "    ";
                writeName(name);
                output += ",\n";
            }
            break;
        }
        output += "}\n";
    }

    void printEnumerators(Type type)
    {
        const Type backing = types.element(type);
        const Signedness signedness = types.signedness(backing);
        const std::uint32_t bits = types.intBits(backing);
        if (bits != 32 || signedness != Signedness::Signed)
        {
            output += " : " + types.toString(backing);
        }
        output += " {\n";
        WideInt next = WideInt::zero(bits);
        for (const Enumerator& item : types.enumerators(type))
        {
            output += "    ";
            writeName(item.name);
            if (item.value != next)
            {
                output += " = " + item.value.toString(signedness);
            }
            output += ",\n";
            next = item.value + WideInt::one(bits);
        }
    }

    void printSymbol(Symbol symbol)
    {
        const SymbolInfo& info = module.info(symbol);
        const Function* function = module.function(symbol);
        const Global* global = module.global(symbol);
        if (info.section.isValid())
        {
            output += std::format("@section({}) ", quoteText(module.text(info.section)));
        }
        if (info.alignment != 0)
        {
            output += std::format("@align({}) ", info.alignment);
        }
        if (function != nullptr)
        {
            output += function->isCold ? "@cold " : "";
            output += function->inlineHint == InlineHint::Prefer  ? "@inline "
                      : function->inlineHint == InlineHint::Never ? "@noinline "
                                                                  : "";
        }
        output += info.visibility == Visibility::Hidden ? "hidden " : "";
        output += info.linkage == Linkage::Weak                       ? "weak "
                  : info.linkage == Linkage::Once                     ? "once "
                  : info.linkage == Linkage::Export && !info.isExtern ? "export "
                                                                      : "";
        output += info.isExtern ? "extern \"C\" " : "";
        if (function != nullptr)
        {
            printFunction(symbol, *function);
            return;
        }
        output += global->isThreadLocal ? "threadlocal " : "";
        output += global->isConst ? "const " : "";
        output += types.toString(global->type) + " ";
        writeName(info.name);
        if (global->body.root.isValid())
        {
            output += " = ";
            BodyPrinter(module, global->body, output).printValue(global->body.root);
        }
        output += ";\n";
    }

    void printFunction(Symbol symbol, const Function& function)
    {
        BodyPrinter printer(module, function.body, output);
        const auto parameters = types.members(function.type);
        output += types.toString(types.element(function.type)) + " ";
        writeName(module.info(symbol).name);
        output += "(";
        for (std::size_t index = 0; index < parameters.size(); ++index)
        {
            output += index == 0 ? "" : ", ";
            output += types.toString(parameters[index]);
            if (index < function.body.localCount() &&
                (function.body.root.isValid() || function.body.data(Local(index)).name.isValid()))
            {
                output += " ";
                output += printer.declare(Local(index));
            }
        }
        if (types.isVariadic(function.type))
        {
            output += parameters.empty() ? "..." : ", ...";
        }
        output += ")";
        if (!function.body.root.isValid())
        {
            output += ";\n";
            return;
        }
        output += " ";
        printer.printBlock(function.body.root);
        output += "\n";
    }

    const Module& module;
    const TypeTable& types;
    std::string output;
    bool wasShort = false;
};

} // namespace

std::string print(const Module& module)
{
    // Types can be nested deeply too.
    std::string text;
    runOnDeepStack([&] { text = ModulePrinter(module).print(); });
    return text;
}

} // namespace blitz::hil
