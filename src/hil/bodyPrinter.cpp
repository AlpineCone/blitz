#include "hil/bodyPrinter.hpp"

#include "blitz/hil/builtins.hpp"
#include "hil/signs.hpp"
#include "types/names.hpp"

#include <algorithm>
#include <format>

namespace blitz::hil
{
namespace
{

bool isImplicit(Conversion conversion)
{
    return conversion >= Conversion::Requalify;
}

} // namespace

std::string quoteText(std::string_view content)
{
    std::string result = "\"";
    for (const char character : content)
    {
        const auto code = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\')
        {
            result += '\\';
            result += character;
        }
        else if (character == '\n')
        {
            result += "\\n";
        }
        else if (character == '\t')
        {
            result += "\\t";
        }
        else if (code < 0x20 || code >= 0x7f)
        {
            result += std::format("\\x{:02x}", code);
        }
        else
        {
            result += character;
        }
    }
    return result + "\"";
}

BodyPrinter::BodyPrinter(const Module& owner, const Body& source, std::string& target)
    : module(owner), types(owner.types), body(source), output(target),
      localNames(source.localCount()), loopNames(source.loopCount())
{
    findLabels();
}

// A jump out of an inner loop needs a label, even if the frontend gave none.
void BodyPrinter::findLabels()
{
    for (std::size_t index = 0; index < loopNames.size(); ++index)
    {
        const Name label = body.data(Loop(index)).label;
        loopNames[index] = label.isValid() ? quoteName(module.text(label)) : std::string();
    }
    if (!body.root.isValid())
    {
        return;
    }
    SmallVector<Loop, 8> open;
    const auto visit = [&](auto&& self, Node node) -> void
    {
        const NodeData& item = body.data(node);
        const bool isLoop = item.kind >= NodeKind::While && item.kind <= NodeKind::ForRange;
        if (isLoop)
        {
            open.push(Loop(item.number));
        }
        if ((item.kind == NodeKind::Break || item.kind == NodeKind::Continue) && !open.empty() &&
            open.back() != Loop(item.number) && loopNames[item.number].empty())
        {
            loopNames[item.number] = std::format("loop{}", item.number + 1);
        }
        for (const Node child : body.children(node))
        {
            self(self, child);
        }
        if (isLoop)
        {
            open.pop();
        }
    };
    visit(visit, body.root);
}

void BodyPrinter::line()
{
    output += '\n';
    output.append(depth * 4, ' ');
}

void BodyPrinter::writeName(Name name)
{
    output += quoteName(module.text(name));
}

void BodyPrinter::writeSymbol(Symbol symbol)
{
    output += quoteName(module.name(symbol));
}

std::string_view BodyPrinter::declare(Local local)
{
    const Name written = body.data(local).name;
    const std::string wanted = written.isValid() ? std::string(module.text(written)) : "value";
    const auto isTaken = [&](const std::string& name)
    {
        const std::string quoted = quoteName(name);
        return std::ranges::any_of(visible, [&](Local other)
        { return localNames[other.index()] == quoted; }) ||
               module.find(name).isValid() || module.findType(name).isValid();
    };
    std::string name = wanted;
    for (unsigned number = 2; isTaken(name); ++number)
    {
        name = std::format("{}{}", wanted, number);
    }
    localNames[local.index()] = quoteName(name);
    visible.push_back(local);
    return localNames[local.index()];
}

// Values

bool BodyPrinter::standsAlone(Node node) const
{
    const NodeData& item = body.data(node);
    switch (item.kind)
    {
    case NodeKind::Integer:
        // Names of cases are written with their type.
        return !types.isInteger(item.type);
    case NodeKind::Float:
    case NodeKind::Null:
    case NodeKind::Zero:
    case NodeKind::Uninit:
    case NodeKind::Make:
    case NodeKind::Match:
        return false;
    case NodeKind::Convert:
        return !isImplicit(item.detailAs<Conversion>());
    case NodeKind::Unary:
    case NodeKind::Rule:
    case NodeKind::Binary:
        return standsAlone(body.child(node, 0));
    case NodeKind::Select:
        return standsAlone(body.child(node, 1)) || standsAlone(body.child(node, 2));
    default:
        return true;
    }
}

Context BodyPrinter::contextBeside(Node other) const
{
    return standsAlone(other) ? Context::Typed : Context::Unknown;
}

void BodyPrinter::printNumber(Node node, Context context)
{
    const Type type = body.type(node);
    const WideInt& value = body.integer(node);
    if (types.kind(type) == TypeKind::ErrorSet)
    {
        writeType(type);
        write(".");
        writeName(types.errors(type)[value.toUnsigned().value_or(1) - 1]);
        return;
    }
    if (types.kind(type) == TypeKind::Enum)
    {
        writeType(type);
        write(".");
        writeName(std::ranges::find(types.enumerators(type), value, &Enumerator::value)->name);
        return;
    }
    write(value.toString(types.signedness(type)));
    if (context == Context::Unknown)
    {
        write(" as ");
        writeType(type);
    }
}

void BodyPrinter::printFloat(Node node, Context context)
{
    const FloatValue& value = body.floating(node);
    const Type type = body.type(node);
    if (!value.isFinite())
    {
        // Infinity and NaN have no literal.
        write("@bitCast(");
        writeType(type);
        write(std::format(", 0x{} as u{})", value.toBits().toString(Signedness::Unsigned, 16),
                          value.format().bits));
        return;
    }
    std::string text = value.toString();
    if (text.find_first_of(".e") == std::string::npos)
    {
        text += ".0";
    }
    write(text);
    if (context == Context::Unknown)
    {
        write(" as ");
        writeType(type);
    }
}

void BodyPrinter::printZero(Node node, Context context)
{
    const Type type = body.type(node);
    if (types.kind(type) == TypeKind::Bool)
    {
        write("false");
        return;
    }
    write(types.isInteger(type)                   ? "0"
          : types.kind(type) == TypeKind::Float   ? "0.0"
          : types.kind(type) == TypeKind::Pointer ? "null"
                                                  : "{}");
    if (context == Context::Unknown)
    {
        write(" as ");
        writeType(type);
    }
}

void BodyPrinter::printArguments(std::span<const Node> arguments)
{
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        write(index == 0 ? "" : ", ");
        printValue(arguments[index]);
    }
}

void BodyPrinter::printList(Node node, Context context)
{
    const Type type = body.type(node);
    const bool isTuple = types.kind(type) == TypeKind::Tuple;
    if (context == Context::Unknown && !isTuple)
    {
        writeType(type);
    }
    write("{");
    if (types.kind(type) == TypeKind::Union)
    {
        write(".");
        writeName(types.fields(type)[body.data(node).number].name);
        write(" = ");
    }
    printArguments(body.children(node));
    write("}");
    if (context == Context::Unknown && isTuple)
    {
        write(" as ");
        writeType(type);
    }
}

void BodyPrinter::printConversion(Node node, Context context)
{
    const NodeData& item = body.data(node);
    const auto conversion = item.detailAs<Conversion>();
    const Node operand = body.child(node, 0);
    if (conversion == Conversion::ToAddress)
    {
        write("@toAddress(");
        printValue(operand, 0, Context::Unknown);
        write(")");
        return;
    }
    for (const NamedConversion& named : NamedConversions)
    {
        if (named.conversion == conversion)
        {
            write(named.name);
            write("(");
            writeType(item.type);
            write(", ");
            printValue(operand, 0,
                       conversion == Conversion::FromAddress ? Context::Typed : Context::Unknown);
            write(")");
            return;
        }
    }
    const bool passesType = conversion == Conversion::ValueToResult && context == Context::Typed;
    printValue(operand, strength::Cast, passesType ? Context::Typed : Context::Unknown);
    if (conversion == Conversion::As || context == Context::Unknown)
    {
        write(" as ");
        writeType(item.type);
    }
}

void BodyPrinter::printBase(Node base)
{
    if (body.kind(base) == NodeKind::Deref)
    {
        const TypeKind kind = types.kind(body.type(base));
        const bool isReached = kind == TypeKind::Struct || kind == TypeKind::Union ||
                               kind == TypeKind::Tuple || kind == TypeKind::Slice ||
                               kind == TypeKind::Array;
        if (isReached)
        {
            printValue(body.child(base, 0), strength::Postfix, Context::Unknown);
            return;
        }
    }
    printValue(base, strength::Postfix, Context::Unknown);
}

void BodyPrinter::printCall(Node node)
{
    const auto children = body.children(node);
    const std::size_t known = types.members(body.type(children[0])).size();
    printValue(children[0], strength::Postfix, Context::Unknown);
    write("(");
    for (std::size_t index = 1; index < children.size(); ++index)
    {
        write(index == 1 ? "" : ", ");
        printValue(children[index], 0, index <= known ? Context::Typed : Context::Unknown);
    }
    write(")");
}

void BodyPrinter::printParts(std::span<const Node> parts)
{
    const bool areUsed = std::ranges::any_of(parts, [&](Node part)
    { return body.data(body.local(part)).name.isValid(); });
    if (!areUsed)
    {
        return;
    }
    write("(");
    for (std::size_t index = 0; index < parts.size(); ++index)
    {
        write(index == 0 ? "" : ", ");
        write(declare(body.local(parts[index])));
    }
    write(")");
}

void BodyPrinter::printIs(Node node)
{
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    printValue(children[0], strength::Compare + 1, Context::Unknown);
    write(" is ");
    if (item.number == NotNull)
    {
        const Local local = body.local(children[1]);
        writeType(body.data(local).type);
        write(" ");
        write(declare(local));
        return;
    }
    writeName(types.variantCases(body.type(children[0]))[item.number].name);
    printParts(children.subspan(1));
}

void BodyPrinter::printCatch(Node node)
{
    const auto children = body.children(node);
    printValue(children[0], strength::Or, Context::Unknown);
    write(" catch ");
    if (children.size() == 3)
    {
        writeType(types.errorSet(body.type(children[0])));
        write(" ");
        write(declare(body.local(children[2])));
        write(" ");
    }
    // An opening brace would start a block here.
    const NodeKind handler = body.kind(children[1]);
    printValue(children[1], 0,
               handler == NodeKind::Make || handler == NodeKind::Zero ? Context::Unknown
                                                                      : Context::Typed);
}

void BodyPrinter::printBuiltin(Node node)
{
    const NodeData& item = body.data(node);
    const auto kind = item.detailAs<BuiltinKind>();
    const BuiltinInfo& info = builtinInfo(kind);
    const auto children = body.children(node);
    write("@");
    write(info.name);
    write("(");
    // The operands that share one type.
    std::size_t shared = 1;
    switch (kind)
    {
    case BuiltinKind::Min:
    case BuiltinKind::Max:
    case BuiltinKind::MultiplyHigh:
    case BuiltinKind::CopySign:
    case BuiltinKind::AddCarry:
    case BuiltinKind::SubtractBorrow:
        shared = 2;
        break;
    case BuiltinKind::Assume:
    case BuiltinKind::StackAllocate:
        shared = 0;
        break;
    default:
        break;
    }
    for (std::size_t index = 0; index < children.size(); ++index)
    {
        write(index == 0 ? "" : ", ");
        Context context = Context::Typed;
        if (index == 0 && shared != 0)
        {
            context = shared == 2 ? contextBeside(children[1]) : Context::Unknown;
        }
        if (index == 1 && (kind == BuiltinKind::RotateLeft || kind == BuiltinKind::RotateRight))
        {
            const Type type = body.type(children[1]);
            const bool isUsual = types.kind(type) == TypeKind::Int && types.intBits(type) == 32 &&
                                 types.signedness(type) == Signedness::Unsigned;
            context = isUsual ? Context::Typed : Context::Unknown;
        }
        if (index == 1 && (kind == BuiltinKind::MemoryCopy || kind == BuiltinKind::MemoryMove))
        {
            context = Context::Unknown;
        }
        printValue(children[index], 0, context);
    }
    for (unsigned index = 0; index < info.orderCount; ++index)
    {
        write(children.empty() && index == 0 ? "." : ", .");
        write(orderingName(builtinOrder(item, index)));
    }
    write(")");
}

void BodyPrinter::printValue(Node node, int weakest, Context context)
{
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    int ownStrength = strength::Postfix;
    const bool isPlain = context == Context::Typed;
    switch (item.kind)
    {
    case NodeKind::Integer:
    {
        const bool isNumber = types.isInteger(item.type);
        const bool isNegative = isNumber && types.signedness(item.type) == Signedness::Signed &&
                                body.integer(node).isNegative();
        ownStrength = !isNumber    ? strength::Postfix
                      : !isPlain   ? strength::Cast
                      : isNegative ? strength::Unary
                                   : strength::Postfix;
        break;
    }
    case NodeKind::Float:
        ownStrength = !body.floating(node).isFinite()    ? strength::Postfix
                      : !isPlain                         ? strength::Cast
                      : body.floating(node).isNegative() ? strength::Unary
                                                         : strength::Postfix;
        break;
    case NodeKind::Null:
    case NodeKind::Zero:
    case NodeKind::Uninit:
        ownStrength = isPlain ? strength::Postfix : strength::Cast;
        break;
    case NodeKind::Make:
        ownStrength = isPlain || types.kind(item.type) != TypeKind::Tuple ? strength::Postfix
                                                                          : strength::Cast;
        break;
    case NodeKind::Unary:
    case NodeKind::AddressOf:
    case NodeKind::Try:
        ownStrength = strength::Unary;
        break;
    case NodeKind::Binary:
        ownStrength = strength::of(item.detailAs<BinaryOperator>());
        break;
    case NodeKind::Compare:
    case NodeKind::Is:
        ownStrength = strength::Compare;
        break;
    case NodeKind::And:
        ownStrength = strength::And;
        break;
    case NodeKind::Or:
        ownStrength = strength::Or;
        break;
    case NodeKind::Select:
    case NodeKind::Catch:
    case NodeKind::Return:
    case NodeKind::Break:
    case NodeKind::Continue:
        ownStrength = strength::Choice;
        break;
    case NodeKind::Convert:
    {
        const auto conversion = item.detailAs<Conversion>();
        if (conversion == Conversion::FromNever)
        {
            printValue(children[0], weakest, context);
            return;
        }
        if (isImplicit(conversion) && isPlain)
        {
            // Nothing of this conversion is visible.
            printValue(children[0], weakest,
                       conversion == Conversion::ValueToResult ? Context::Typed : Context::Unknown);
            return;
        }
        const bool isWritten = conversion == Conversion::As || isImplicit(conversion);
        ownStrength = isWritten ? strength::Cast : strength::Postfix;
        break;
    }
    default:
        break;
    }
    if (ownStrength < weakest)
    {
        write("(");
    }
    switch (item.kind)
    {
    case NodeKind::Integer:
        printNumber(node, context);
        break;
    case NodeKind::Float:
        printFloat(node, context);
        break;
    case NodeKind::Bool:
        write(item.number != 0 ? "true" : "false");
        break;
    case NodeKind::Text:
        write(quoteText(module.text(Name(item.number))));
        break;
    case NodeKind::Null:
    case NodeKind::Uninit:
        write(item.kind == NodeKind::Null ? "null" : "uninit");
        if (!isPlain)
        {
            write(" as ");
            writeType(item.type);
        }
        break;
    case NodeKind::Zero:
        printZero(node, context);
        break;
    case NodeKind::Variable:
        write(localNames[item.number]);
        break;
    case NodeKind::Global:
    case NodeKind::Function:
        writeSymbol(Symbol(item.number));
        break;
    case NodeKind::Deref:
        printValue(children[0], strength::Postfix, Context::Unknown);
        write(".*");
        break;
    case NodeKind::Member:
    {
        const Type base = body.type(children[0]);
        printBase(children[0]);
        write(".");
        if (types.kind(base) == TypeKind::Slice)
        {
            write(item.number == 0 ? "ptr" : "len");
        }
        else if (types.kind(base) == TypeKind::Tuple)
        {
            write(std::format("{}", item.number));
        }
        else
        {
            writeName(types.fields(base)[item.number].name);
        }
        break;
    }
    case NodeKind::Element:
    {
        const Type type = body.type(children[1]);
        const bool isUsual = types.kind(type) == TypeKind::PointerInt &&
                             types.signedness(type) == Signedness::Unsigned;
        printBase(children[0]);
        write("[");
        printValue(children[1], 0, isUsual ? Context::Typed : Context::Unknown);
        write("]");
        break;
    }
    case NodeKind::Unary:
    {
        constexpr std::string_view signs[] = {"-", "~", "!"};
        write(signOf(signs, item.detailAs<UnaryOperator>()));
        printValue(children[0], strength::Unary, Context::Unknown);
        break;
    }
    case NodeKind::Binary:
    {
        const auto operation = item.detailAs<BinaryOperator>();
        const bool isShift = operation >= BinaryOperator::ShiftLeft;
        const bool isPointer = types.kind(item.type) == TypeKind::Pointer;
        Context left = contextBeside(children[1]);
        Context right = Context::Typed;
        if (isShift || isPointer)
        {
            // These have operands of different types.
            const Type type = body.type(children[1]);
            const bool isVector = types.kind(type) == TypeKind::Vector;
            const bool isUsual = isPointer ? types.kind(type) == TypeKind::PointerInt &&
                                                 types.signedness(type) == Signedness::Signed
                                           : types.kind(type) == TypeKind::Int &&
                                                 types.intBits(type) == 32 &&
                                                 types.signedness(type) == Signedness::Unsigned;
            left = Context::Unknown;
            right = isUsual || isVector ? Context::Typed : Context::Unknown;
        }
        printValue(children[0], ownStrength, left);
        write(std::format(" {} ", signOf(OperatorSigns, operation)));
        printValue(children[1], ownStrength + 1, right);
        break;
    }
    case NodeKind::Compare:
        printValue(children[0], ownStrength + 1, contextBeside(children[1]));
        write(std::format(" {} ", signOf(ComparisonSigns, item.detailAs<Comparison>())));
        printValue(children[1], ownStrength + 1);
        break;
    case NodeKind::And:
    case NodeKind::Or:
        printValue(children[0], ownStrength);
        write(item.kind == NodeKind::And ? " && " : " || ");
        printValue(children[1], ownStrength + 1);
        break;
    case NodeKind::Convert:
        printConversion(node, context);
        break;
    case NodeKind::AddressOf:
        write("&");
        printValue(children[0], strength::Unary, Context::Unknown);
        break;
    case NodeKind::SliceOf:
        printBase(body.kind(children[0]) == NodeKind::AddressOf ? body.child(children[0], 0)
                                                                : children[0]);
        write("[");
        for (const std::size_t index : {1U, 2U})
        {
            write(index == 2 ? ".." : "");
            if (body.kind(children[index]) != NodeKind::Empty)
            {
                const Type type = body.type(children[index]);
                const bool isUsual = types.kind(type) == TypeKind::PointerInt &&
                                     types.signedness(type) == Signedness::Unsigned;
                printValue(children[index], strength::Or,
                           isUsual ? Context::Typed : Context::Unknown);
            }
        }
        write("]");
        break;
    case NodeKind::Make:
        printList(node, context);
        break;
    case NodeKind::MakeCase:
        writeType(item.type);
        write(".");
        writeName(types.variantCases(item.type)[item.number].name);
        if (!children.empty())
        {
            // The values of a tuple are written one by one.
            const bool isList = body.kind(children[0]) == NodeKind::Make &&
                                types.kind(body.type(children[0])) == TypeKind::Tuple;
            write("(");
            printArguments(isList ? body.children(children[0]) : children);
            write(")");
        }
        break;
    case NodeKind::Call:
        printCall(node);
        break;
    case NodeKind::Select:
        printValue(children[0], strength::Or);
        write(" ? ");
        printValue(children[1], 0, isPlain ? Context::Typed : contextBeside(children[2]));
        write(" : ");
        printValue(children[2], 0);
        break;
    case NodeKind::Is:
        printIs(node);
        break;
    case NodeKind::Try:
        write("try ");
        printValue(children[0], strength::Unary, Context::Unknown);
        break;
    case NodeKind::Catch:
        printCatch(node);
        break;
    case NodeKind::Rule:
        write(signOf(RuleNames, item.detailAs<RuleKind>()));
        write("(");
        printValue(children[0], 0,
                   item.detailAs<RuleKind>() == RuleKind::Overflowing ? Context::Unknown : context);
        write(")");
        break;
    case NodeKind::Builtin:
        printBuiltin(node);
        break;
    case NodeKind::Match:
        printMatch(node, context);
        break;
    case NodeKind::Block:
        printBlock(node);
        break;
    case NodeKind::Return:
        write("return");
        if (!children.empty())
        {
            write(" ");
            printValue(children[0]);
        }
        break;
    case NodeKind::Break:
    case NodeKind::Continue:
        write(item.kind == NodeKind::Break ? "break" : "continue");
        if (!openLoops.empty() && openLoops.back() != Loop(item.number))
        {
            write(" ");
            write(loopNames[item.number]);
        }
        break;
    default:
        write("<unknown>");
        break;
    }
    if (ownStrength < weakest)
    {
        write(")");
    }
}

// Statements

void BodyPrinter::printMatch(Node node, Context context)
{
    const auto children = body.children(node);
    const Type variant = body.type(children[0]);
    const TypeKind kind = types.kind(body.type(node));
    const bool hasValue = kind != TypeKind::Void && kind != TypeKind::Never;
    write("match (");
    printValue(children[0], 0, Context::Unknown);
    write(") {");
    ++depth;
    for (const Node item : children.subspan(1))
    {
        const std::size_t mark = visible.size();
        const auto parts = body.children(item);
        const Node content = parts.back();
        const std::uint64_t position = body.data(item).number;
        line();
        if (position == ElseCase)
        {
            write("else");
        }
        else
        {
            writeName(types.variantCases(variant)[position].name);
            printParts(parts.first(parts.size() - 1));
        }
        write(" => ");
        if (hasValue && body.kind(content) != NodeKind::Block)
        {
            printValue(content, 0, context);
            write(";");
        }
        else
        {
            printBlock(content);
        }
        visible.resize(mark);
    }
    --depth;
    line();
    write("}");
}

void BodyPrinter::printStatements(Node block)
{
    if (body.kind(block) != NodeKind::Block)
    {
        printStatement(block);
        return;
    }
    for (const Node item : body.children(block))
    {
        printStatement(item);
    }
}

void BodyPrinter::printBlock(Node node)
{
    const std::size_t mark = visible.size();
    write("{");
    ++depth;
    printStatements(node);
    --depth;
    line();
    write("}");
    visible.resize(mark);
}

void BodyPrinter::printLabel(Loop loop)
{
    if (!loopNames[loop.index()].empty())
    {
        write(loopNames[loop.index()]);
        write(": ");
    }
}

void BodyPrinter::printSimple(Node node)
{
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    switch (item.kind)
    {
    case NodeKind::Declare:
    {
        const Local local(item.number);
        const std::size_t mark = visible.size();
        // The value cannot see the new name, but the text is written in this order.
        std::string name(declare(local));
        visible.resize(mark);
        write(body.data(local).isConst ? "const " : "");
        writeType(body.data(local).type);
        write(" ");
        write(name);
        if (!children.empty())
        {
            write(" = ");
            printValue(children[0]);
        }
        visible.resize(mark);
        visible.push_back(local);
        break;
    }
    case NodeKind::Unpack:
    {
        std::string value;
        std::swap(value, output);
        printValue(children[0], 0, Context::Unknown);
        std::swap(value, output);
        write("(");
        for (std::size_t index = 1; index < children.size(); ++index)
        {
            const Local local = body.local(children[index]);
            write(index == 1 ? "" : ", ");
            write(body.data(local).isConst ? "const " : "");
            writeType(body.data(local).type);
            write(" ");
            write(declare(local));
        }
        write(") = ");
        write(value);
        break;
    }
    case NodeKind::Assign:
        printValue(children[0], 0, Context::Unknown);
        write(" = ");
        printValue(children[1]);
        break;
    case NodeKind::Update:
    {
        const auto operation = item.detailAs<BinaryOperator>();
        const Type type = body.type(children[1]);
        const bool isShift = operation >= BinaryOperator::ShiftLeft;
        const bool isPointer = types.kind(body.type(children[0])) == TypeKind::Pointer;
        const bool isUsual =
            isPointer ? types.kind(type) == TypeKind::PointerInt &&
                            types.signedness(type) == Signedness::Signed
                      : !isShift || types.kind(type) == TypeKind::Vector ||
                            (types.kind(type) == TypeKind::Int && types.intBits(type) == 32 &&
                             types.signedness(type) == Signedness::Unsigned);
        printValue(children[0], 0, Context::Unknown);
        write(std::format(" {}= ", signOf(OperatorSigns, operation)));
        printValue(children[1], 0, isUsual ? Context::Typed : Context::Unknown);
        break;
    }
    default:
        printValue(node, 0, Context::Unknown);
        break;
    }
}

void BodyPrinter::printIf(Node node)
{
    const auto children = body.children(node);
    const std::size_t mark = visible.size();
    write("if (");
    printValue(children[0]);
    write(") ");
    printBlock(children[1]);
    visible.resize(mark);
    if (body.kind(children[2]) == NodeKind::Empty)
    {
        return;
    }
    line();
    write("else ");
    if (body.kind(children[2]) == NodeKind::If)
    {
        printIf(children[2]);
    }
    else
    {
        printBlock(children[2]);
    }
}

void BodyPrinter::printFor(Node node)
{
    const auto children = body.children(node);
    write("for (");
    if (body.kind(children[0]) != NodeKind::Empty)
    {
        printSimple(children[0]);
    }
    write("; ");
    const NodeData& condition = body.data(children[1]);
    if (condition.kind != NodeKind::Bool || condition.number == 0)
    {
        printValue(children[1]);
    }
    write("; ");
    if (body.kind(children[2]) != NodeKind::Empty)
    {
        printSimple(children[2]);
    }
    write(") ");
    printBlock(children[3]);
}

void BodyPrinter::printForIn(Node node)
{
    const auto children = body.children(node);
    const bool isRange = body.kind(node) == NodeKind::ForRange;
    std::string values;
    std::swap(values, output);
    if (isRange)
    {
        printValue(children[1], strength::Or);
        write("..");
        printValue(children[2], strength::Or);
    }
    else
    {
        printBase(children[2]);
    }
    std::swap(values, output);
    const Local value = body.local(children[0]);
    write("for (");
    writeType(body.data(value).type);
    write(" ");
    write(declare(value));
    if (!isRange && body.kind(children[1]) != NodeKind::Empty)
    {
        const Local index = body.local(children[1]);
        write(", ");
        writeType(body.data(index).type);
        write(" ");
        write(declare(index));
    }
    write(" in ");
    write(values);
    write(") ");
    printBlock(children[3]);
}

void BodyPrinter::printSwitch(Node node)
{
    const auto children = body.children(node);
    write("switch (");
    printValue(children[0], 0, Context::Unknown);
    write(") {");
    for (const Node item : children.subspan(1))
    {
        const auto parts = body.children(item);
        line();
        write(parts.size() == 1 ? "else" : "case ");
        for (std::size_t index = 0; index + 1 < parts.size(); ++index)
        {
            write(index == 0 ? "" : ", ");
            if (body.kind(parts[index]) == NodeKind::Range)
            {
                printValue(body.child(parts[index], 0), strength::Or);
                write("..");
                printValue(body.child(parts[index], 1), strength::Or);
            }
            else
            {
                printValue(parts[index]);
            }
        }
        write(":");
        const std::size_t mark = visible.size();
        ++depth;
        printStatements(parts.back());
        --depth;
        visible.resize(mark);
    }
    line();
    write("}");
}

void BodyPrinter::printStatement(Node node)
{
    const NodeData& item = body.data(node);
    const std::size_t mark = visible.size();
    line();
    switch (item.kind)
    {
    case NodeKind::Block:
        printBlock(node);
        return;
    case NodeKind::If:
        printIf(node);
        break;
    case NodeKind::While:
    case NodeKind::For:
    case NodeKind::ForEach:
    case NodeKind::ForRange:
        printLabel(Loop(item.number));
        openLoops.emplace_back(item.number);
        if (item.kind == NodeKind::While)
        {
            write("while (");
            printValue(body.child(node, 0));
            write(") ");
            printBlock(body.child(node, 1));
        }
        else if (item.kind == NodeKind::For)
        {
            printFor(node);
        }
        else
        {
            printForIn(node);
        }
        openLoops.pop_back();
        break;
    case NodeKind::Switch:
        printSwitch(node);
        break;
    case NodeKind::Match:
        printMatch(node, Context::Unknown);
        break;
    case NodeKind::Fallthrough:
        write("fallthrough;");
        break;
    case NodeKind::Defer:
    {
        write("defer ");
        const Node content = body.child(node, 0);
        if (body.kind(content) >= NodeKind::Block && body.kind(content) != NodeKind::Assign &&
            body.kind(content) != NodeKind::Update)
        {
            printBlock(content);
        }
        else
        {
            printSimple(content);
            write(";");
        }
        break;
    }
    default:
        printSimple(node);
        write(";");
        break;
    }
    if (item.kind != NodeKind::Declare && item.kind != NodeKind::Unpack)
    {
        visible.resize(mark);
    }
}

} // namespace blitz::hil
