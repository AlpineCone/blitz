#include "blitz/lil/text.hpp"
#include "lil/operandTypes.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <iterator>
#include <string_view>
#include <vector>

namespace blitz::lil
{
namespace
{

bool isPlainSymbol(std::string_view name)
{
    const auto isInner = [](unsigned char character)
    {
        return character < 128 && (std::isalnum(character) != 0 || character == '_' ||
                                   character == '$' || character == '.');
    };
    return !name.empty() && std::isdigit(static_cast<unsigned char>(name.front())) == 0 &&
           name.front() != '.' && std::ranges::all_of(name, isInner);
}

void appendQuoted(std::string& text, std::string_view content)
{
    text += '"';
    for (const char character : content)
    {
        const auto code = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\')
        {
            text += '\\';
            text += character;
        }
        else if (character == '\n')
        {
            text += "\\n";
        }
        else if (code < 32 || code >= 127)
        {
            std::format_to(std::back_inserter(text), "\\{:02x}", code);
        }
        else
        {
            text += character;
        }
    }
    text += '"';
}

std::string symbolText(const Module& module, Symbol symbol)
{
    const std::string_view name = module.name(symbol);
    std::string text = "@";
    if (isPlainSymbol(name))
    {
        text += name;
    }
    else
    {
        appendQuoted(text, name);
    }
    return text;
}

std::string_view conventionName(CallingConvention convention)
{
    switch (convention)
    {
    case CallingConvention::Auto:
        return "auto";
    case CallingConvention::C:
        return "c";
    case CallingConvention::SysV:
        return "sysv";
    case CallingConvention::Win64:
        return "win64";
    }
    return "invalid";
}

// Everything after the result types.
void appendSignatureEnd(std::string& text, const Signature& signature,
                        CallingConvention defaultConvention)
{
    for (std::size_t index = 0; index < signature.results.size(); ++index)
    {
        text += index == 0 ? " -> " : ", ";
        text += signature.results[index].toString();
    }
    if (signature.convention != defaultConvention)
    {
        std::format_to(std::back_inserter(text), " conv({})", conventionName(signature.convention));
    }
    text += signature.neverReturns ? " noreturn" : "";
    text += signature.neverUnwinds ? " nounwind" : "";
}

void appendParameter(std::string& text, const Parameter& parameter)
{
    text += parameter.type.toString();
    text += parameter.extension == Extension::Sign   ? " sext"
            : parameter.extension == Extension::Zero ? " zext"
                                                     : "";
    if (parameter.pass != PassKind::Direct)
    {
        std::format_to(std::back_inserter(text), " {}({}, {})",
                       parameter.pass == PassKind::StructReturn ? "sret" : "byval", parameter.size,
                       parameter.alignment);
    }
    text += parameter.nonNull ? " nonnull" : "";
}

void appendSignature(std::string& text, const Signature& signature)
{
    text += "fn(";
    for (std::size_t index = 0; index < signature.parameters.size(); ++index)
    {
        text += index == 0 ? "" : ", ";
        appendParameter(text, signature.parameters[index]);
    }
    text += !signature.isVariadic ? "" : signature.parameters.empty() ? "..." : ", ...";
    text += ')';
    appendSignatureEnd(text, signature, CallingConvention::C);
}

// The words that stand before `fn`, `var` or `const`.
std::string linkageText(const SymbolInfo& info, bool isDeclaration)
{
    std::string text;
    if (info.linkage == Linkage::Weak)
    {
        text += "weak ";
    }
    else if (info.linkage == Linkage::Once)
    {
        text += "once ";
    }
    else if (info.linkage == Linkage::Export && !isDeclaration)
    {
        text += "export ";
    }
    text += info.visibility == Visibility::Hidden      ? "hidden "
            : info.visibility == Visibility::Protected ? "protected "
                                                       : "";
    text += isDeclaration ? "extern " : "";
    return text;
}

void appendPlacement(std::string& text, const Module& module, const SymbolInfo& info)
{
    if (info.section.isValid())
    {
        text += " section(";
        appendQuoted(text, module.text(info.section));
        text += ')';
    }
    if (info.alignment != 0)
    {
        std::format_to(std::back_inserter(text), " align {}", info.alignment);
    }
}

class FunctionPrinter
{
public:
    explicit FunctionPrinter(const Function& target) : function(target)
    {
        valueNumbers.resize(function.valueCapacity());
        blockNumbers.resize(function.blockCapacity());
        // Numbers follow the order in which the text defines things.
        const auto numberResults = [&](Instruction instruction)
        {
            for (const Value value : function.results(instruction))
            {
                numberValue(value);
            }
        };
        if (!function.isDeclaration())
        {
            for (const Value value : function.parameters())
            {
                numberValue(value);
            }
        }
        for (const SlotData& slot : function.slots())
        {
            numberValue(slot.address);
        }
        forEachFloating(numberResults);
        for (const Block block : function.blocks())
        {
            blockNumbers[block.index()] =
                function.name(block).empty() ? ++blockCount : std::uint32_t{0};
            if (block != function.entry())
            {
                for (const Value value : function.parameters(block))
                {
                    numberValue(value);
                }
            }
            for (const Instruction instruction : function.instructions(block))
            {
                numberResults(instruction);
            }
        }
    }

    void appendFunction(std::string& text) const
    {
        const Module& module = function.module();
        const SymbolInfo& info = module.info(function.symbol());
        const Signature& signature = function.signature();
        const bool isDeclaration = function.isDeclaration();
        text += linkageText(info, isDeclaration);
        text += "fn ";
        text += symbolText(module, function.symbol());
        text += '(';
        for (std::size_t index = 0; index < signature.parameters.size(); ++index)
        {
            text += index == 0 ? "" : ", ";
            appendParameter(text, signature.parameters[index]);
            if (!isDeclaration)
            {
                text += ' ';
                text += valueText(function.parameters()[index]);
            }
        }
        text += !signature.isVariadic ? "" : signature.parameters.empty() ? "..." : ", ...";
        text += ')';
        appendSignatureEnd(text, signature,
                           info.linkage == Linkage::Internal && !isDeclaration
                               ? CallingConvention::Auto
                               : CallingConvention::C);
        text += function.isCold ? " cold" : "";
        text += function.inlineHint == InlineHint::Prefer  ? " inline"
                : function.inlineHint == InlineHint::Never ? " noinline"
                                                           : "";
        appendPlacement(text, module, info);
        if (isDeclaration)
        {
            text += '\n';
            return;
        }
        text += " {\n";
        for (const SlotData& slot : function.slots())
        {
            std::format_to(std::back_inserter(text), "slot {} {} align {}\n",
                           valueText(slot.address), slot.size, slot.alignment);
        }
        if (function.hasFloating())
        {
            text += "floating:\n";
            forEachFloating([&](Instruction instruction) { appendLine(text, instruction); });
        }
        for (const Block block : function.blocks())
        {
            text += blockText(block);
            const std::span<const Value> parameters = function.parameters(block);
            if (block != function.entry() && !parameters.empty())
            {
                text += '(';
                for (std::size_t index = 0; index < parameters.size(); ++index)
                {
                    text += index == 0 ? "" : ", ";
                    text += function.type(parameters[index]).toString();
                    text += ' ';
                    text += valueText(parameters[index]);
                }
                text += ')';
            }
            text += ":\n";
            for (const Instruction instruction : function.instructions(block))
            {
                appendLine(text, instruction);
            }
        }
        text += "}\n";
    }

    void appendInstruction(std::string& text, Instruction instruction) const
    {
        const InstructionInfo& info = function.info(instruction);
        const ValueRange results = function.results(instruction);
        for (std::size_t index = 0; index < results.size(); ++index)
        {
            text += index == 0 ? "" : ", ";
            text += valueText(results[index]);
        }
        text += results.empty() ? "" : " = ";
        text += operationName(info.opcode, info.detail);
        const bool isUsualPointer = operationInfo(info.opcode).typeClass == TypeClass::Pointer &&
                                    info.type == Type::pointer();
        if (info.type.isValid() && !isUsualPointer)
        {
            text += '.';
            text += info.type.toString();
        }
        text += toString(info.flags);
        appendOperands(text, instruction, info);
    }

    [[nodiscard]] std::string blockText(Block block) const
    {
        const std::string_view name = function.name(block);
        return name.empty() ? std::format(".{}", blockNumbers[block.index()]) : std::string(name);
    }

private:
    void numberValue(Value value)
    {
        if (function.name(value).empty())
        {
            valueNumbers[value.index()] = valueCount++;
        }
    }

    template <typename Visit>
    void forEachFloating(Visit&& visit) const
    {
        if (!function.hasFloating())
        {
            return;
        }
        for (std::size_t index = 0; index < function.instructionCapacity(); ++index)
        {
            if (function.isFloating(Instruction(index)))
            {
                visit(Instruction(index));
            }
        }
    }

    void appendLine(std::string& text, Instruction instruction) const
    {
        text += "    ";
        appendInstruction(text, instruction);
        text += '\n';
    }

    [[nodiscard]] std::string valueText(Value value) const
    {
        const std::string_view name = function.name(value);
        return name.empty() ? std::format("%{}", valueNumbers[value.index()])
                            : std::format("%{}", name);
    }

    // A constant without its type.
    void appendConstant(std::string& text, Value value) const
    {
        const ValueData& data = function.data(value);
        switch (data.kind)
        {
        case ValueKind::Poison:
            text += "poison";
            return;
        case ValueKind::Address:
            text += symbolText(function.module(), Symbol(data.owner));
            return;
        case ValueKind::Splat:
            text += "splat ";
            appendConstant(text, Value(data.owner));
            return;
        case ValueKind::Vector:
        {
            text += '<';
            const auto lanes = function.constantLanes(value);
            for (std::size_t index = 0; index < lanes.size(); ++index)
            {
                text += index == 0 ? "" : ", ";
                appendConstant(text, lanes[index]);
            }
            text += '>';
            return;
        }
        default:
            break;
        }
        const std::optional<WideInt> bits = function.constantBits(value);
        if (!bits)
        {
            return;
        }
        if (data.type.isBool())
        {
            text += bits->isZero() ? "false" : "true";
        }
        else if (data.type.isInt())
        {
            text += bits->toString(Signedness::Signed);
        }
        else if (data.type.isPointer())
        {
            text += "null";
        }
        else
        {
            appendFloat(text, FloatValue::fromBits(data.type.floatKind(), *bits));
        }
    }

    static void appendFloat(std::string& text, const FloatValue& value)
    {
        const std::string decimal = value.toString();
        const Result<FloatResult> back = FloatValue::parse(decimal, value.kind());
        if (back && back->value == value)
        {
            text += decimal;
            return;
        }
        std::format_to(std::back_inserter(text), "bits(0x{})",
                       value.toBits().toString(Signedness::Unsigned, 16));
    }

    void appendOperand(std::string& text, Value value, Type expected) const
    {
        if (!value.isValid())
        {
            text += "%<missing>";
            return;
        }
        if (!function.isConstant(value))
        {
            text += valueText(value);
            return;
        }
        const Type type = function.type(value);
        const ValueKind kind = function.data(value).kind;
        // Booleans, `null` and addresses speak for themselves.
        const bool isObvious =
            !expected.isValid() &&
            ((type == Type::pointer() && (kind == ValueKind::Bits || kind == ValueKind::Address)) ||
             (type.isBool() && kind == ValueKind::Bits));
        if (type != expected && !isObvious)
        {
            text += type.toString();
            text += ' ';
        }
        appendConstant(text, value);
    }

    // Operands `first` to `last` with commas between them.
    void appendList(std::string& text, Instruction instruction, std::size_t first,
                    std::size_t last) const
    {
        const std::span<const Value> operands = function.operands(instruction);
        for (std::size_t index = first; index < last; ++index)
        {
            text += index == first ? "" : ", ";
            appendOperand(text, operands[index], expectedOperandType(function, instruction, index));
        }
    }

    void appendTarget(std::string& text, Instruction instruction, std::size_t index) const
    {
        const BlockTarget& target = function.targets(instruction)[index];
        const std::span<const Value> arguments = function.targetArguments(instruction, index);
        text += blockText(target.block);
        if (!arguments.empty())
        {
            const auto first =
                static_cast<std::size_t>(arguments.data() - function.operands(instruction).data());
            text += '(';
            appendList(text, instruction, first, first + arguments.size());
            text += ')';
        }
        if (target.weight != 0)
        {
            std::format_to(std::back_inserter(text), " weight {}", target.weight);
        }
    }

    void appendCall(std::string& text, Instruction instruction, const InstructionInfo& info) const
    {
        std::size_t first = 0;
        std::size_t last = function.operands(instruction).size();
        for (const BlockTarget& target : function.targets(instruction))
        {
            last -= target.argumentCount;
        }
        text += ' ';
        if (isIndirectCall(info.opcode))
        {
            appendSignature(text, function.signature(info.signature()));
            text += " at ";
            appendList(text, instruction, 0, 1);
            first = 1;
        }
        else
        {
            text += symbolText(function.module(), info.symbol());
        }
        text += '(';
        appendList(text, instruction, first, last);
        text += ')';
        for (std::size_t index = 0; index < function.targets(instruction).size(); ++index)
        {
            text += ", ";
            appendTarget(text, instruction, index);
        }
    }

    void appendOperands(std::string& text, Instruction instruction,
                        const InstructionInfo& info) const
    {
        const std::span<const Value> operands = function.operands(instruction);
        const std::span<const BlockTarget> targets = function.targets(instruction);
        if (isCall(info.opcode))
        {
            appendCall(text, instruction, info);
            return;
        }
        switch (info.opcode)
        {
        case Opcode::Jump:
            text += ' ';
            appendTarget(text, instruction, 0);
            return;
        case Opcode::Branch:
            text += ' ';
            appendList(text, instruction, 0, 1);
            text += ", ";
            appendTarget(text, instruction, 0);
            text += ", ";
            appendTarget(text, instruction, 1);
            return;
        case Opcode::Switch:
            text += ' ';
            appendList(text, instruction, 0, 1);
            for (std::size_t index = 0; index < targets.size(); ++index)
            {
                text += ", ";
                if (index != 0)
                {
                    appendOperand(text, targets[index].caseValue, info.type);
                    text += ": ";
                }
                appendTarget(text, instruction, index);
            }
            return;
        case Opcode::Trap:
            text += ' ';
            text += detailNames(DetailKind::TrapReason)[info.detail];
            return;
        case Opcode::TlsAddr:
            text += ' ';
            text += symbolText(function.module(), info.symbol());
            return;
        case Opcode::Fence:
            text += ' ';
            text += orderingNames()[static_cast<std::size_t>(info.ordering)];
            return;
        default:
            break;
        }
        text += operands.empty() ? "" : " ";
        appendList(text, instruction, 0, operands.size());
        appendDetails(text, instruction, info);
    }

    // What follows the operands.
    void appendDetails(std::string& text, Instruction instruction,
                       const InstructionInfo& info) const
    {
        const auto appendOrdering = [&](Ordering ordering)
        {
            text += ", ";
            text += orderingNames()[static_cast<std::size_t>(ordering)];
        };
        switch (info.opcode)
        {
        case Opcode::PtrAdd:
            if (info.immediate != 1)
            {
                std::format_to(std::back_inserter(text), " * {}", info.immediate);
            }
            break;
        case Opcode::FClass:
            appendClasses(text, info.immediate);
            break;
        case Opcode::Shuffle:
            appendLanes(text, function.shuffleLanes(instruction));
            break;
        case Opcode::AtomicLoad:
        case Opcode::AtomicStore:
        case Opcode::AtomicRmw:
            appendOrdering(info.ordering);
            break;
        case Opcode::AtomicCas:
            appendOrdering(info.ordering);
            appendOrdering(info.failureOrdering);
            break;
        default:
            break;
        }
        if (operationInfo(info.opcode).has(Trait::HasAlignment) &&
            info.alignment() != defaultAlignment(info, function.module().layout()))
        {
            std::format_to(std::back_inserter(text), ", align {}", info.alignment());
        }
    }

    static void appendClasses(std::string& text, std::uint64_t classes)
    {
        std::string_view separator = ", ";
        for (std::size_t bit = 0; bit < FloatClassCount; ++bit)
        {
            if ((classes >> bit & 1) != 0)
            {
                text += separator;
                text += floatClassNames()[bit];
                separator = "|";
            }
        }
    }

    static void appendLanes(std::string& text, std::span<const std::uint32_t> lanes)
    {
        text += ", [";
        for (std::size_t index = 0; index < lanes.size(); ++index)
        {
            text += index == 0 ? "" : ", ";
            text += lanes[index] == PoisonLane ? "_" : std::format("{}", lanes[index]);
        }
        text += ']';
    }

    const Function& function;
    std::vector<std::uint32_t> valueNumbers;
    std::vector<std::uint32_t> blockNumbers;
    std::uint32_t valueCount = 0;
    std::uint32_t blockCount = 0;
};

void appendBytes(std::string& text, std::span<const std::uint8_t> bytes)
{
    // Long runs of zeros are common, and shorter to write as a count.
    constexpr std::size_t shortestRun = 16;
    std::size_t start = 0;
    std::size_t position = 0;
    const auto flush = [&]
    {
        if (position > start)
        {
            text += "bytes ";
            appendQuoted(text,
                         {reinterpret_cast<const char*>(bytes.data()) + start, position - start});
        }
    };
    while (position < bytes.size())
    {
        std::size_t end = position;
        while (end < bytes.size() && bytes[end] == 0)
        {
            ++end;
        }
        if (end - position >= shortestRun)
        {
            flush();
            text += position > start ? ", " : "";
            std::format_to(std::back_inserter(text), "zero {}", end - position);
            text += end < bytes.size() ? ", " : "";
            start = end;
            position = end;
        }
        else
        {
            position = std::max(end, position + 1);
        }
    }
    flush();
}

void appendGlobal(std::string& text, const Module& module, Symbol symbol)
{
    const Global& global = *module.global(symbol);
    const SymbolInfo& info = module.info(symbol);
    text += linkageText(info, global.isDeclaration);
    text += global.isConst ? "const " : "var ";
    text += global.isThreadLocal ? "threadlocal " : "";
    text += symbolText(module, symbol);
    appendPlacement(text, module, info);
    if (global.isDeclaration)
    {
        text += '\n';
        return;
    }
    text += " {";
    std::string_view separator = " ";
    const std::span<const std::uint8_t> bytes = global.bytes;
    const std::size_t pointerSize = module.layout().pointer().size;
    std::size_t position = 0;
    const auto appendUntil = [&](std::size_t end)
    {
        if (end > position)
        {
            text += separator;
            appendBytes(text, bytes.subspan(position, end - position));
            separator = ", ";
        }
    };
    for (const AddressItem& item : global.addresses)
    {
        appendUntil(item.offset);
        text += separator;
        text += "ptr ";
        text += symbolText(module, item.symbol);
        if (item.addend != 0)
        {
            const auto distance = static_cast<std::uint64_t>(item.addend);
            std::format_to(std::back_inserter(text), " {} {}", item.addend < 0 ? '-' : '+',
                           item.addend < 0 ? 0 - distance : distance);
        }
        separator = ", ";
        position = item.offset + pointerSize;
    }
    appendUntil(bytes.size());
    if (global.zeroTail != 0)
    {
        std::format_to(std::back_inserter(text), "{}zero {}", separator, global.zeroTail);
    }
    text += " }\n";
}

} // namespace

std::string print(const Module& module)
{
    std::string text = std::format("target \"{}\"\n", module.target().toString());
    bool wasGlobal = false;
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Symbol symbol(index);
        const bool isGlobal = module.global(symbol) != nullptr;
        // Globals and declarations stand together, and an empty line separates the rest.
        const bool isShort = isGlobal || module.isDeclaration(symbol);
        text += isShort && wasGlobal ? "" : "\n";
        wasGlobal = isShort;
        if (isGlobal)
        {
            appendGlobal(text, module, symbol);
        }
        else
        {
            text += print(*module.function(symbol));
        }
    }
    return text;
}

std::string print(const Function& function)
{
    std::string text;
    FunctionPrinter(function).appendFunction(text);
    return text;
}

std::string print(const Function& function, Instruction instruction)
{
    std::string text;
    FunctionPrinter(function).appendInstruction(text, instruction);
    return text;
}

std::string blockName(const Function& function, Block block)
{
    return FunctionPrinter(function).blockText(block);
}

} // namespace blitz::lil
