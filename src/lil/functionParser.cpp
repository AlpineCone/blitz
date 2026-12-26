#include "lil/functionParser.hpp"

#include "lil/operandTypes.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <string>
#include <utility>

namespace blitz::lil
{

bool FunctionParser::run()
{
    constexpr std::size_t mostErrors = 20;
    if (!findBlocks())
    {
        return false;
    }
    for (std::size_t index = 0; index < parameterTokens.size(); ++index)
    {
        if (parameterTokens[index].kind == TokenKind::Local &&
            !define(parameterTokens[index], function.parameters()[index]))
        {
            ++errorCount;
        }
    }
    if (!readSlots())
    {
        return false;
    }
    while (!reader.isAt('}') && !reader.isAt(TokenKind::End) && errorCount < mostErrors)
    {
        const std::size_t start = reader.position;
        const bool isLabel = labels.contains(static_cast<std::uint32_t>(start));
        if (!(isLabel ? readBlockStart() : readInstruction()))
        {
            ++errorCount;
            reader.position = std::max(reader.position, start + 1);
            recover();
        }
    }
    // A bad line often defines a value, so unknown names would only repeat its error.
    return errorCount == 0 && resolveFixups() && reader.readPunctuation('}');
}

// Skips to the next line that can start an instruction or a block.
void FunctionParser::recover()
{
    while (!reader.isAt(TokenKind::End) && !reader.isAt('}') && !reader.peek().startsLine)
    {
        reader.advance();
    }
}

// Blocks may be used before they appear, so their labels and parameters are read first. A label
// is a word followed by a colon, with an optional list in parentheses between the two.
bool FunctionParser::findBlocks()
{
    const std::size_t start = reader.position;
    bool isFirst = true;
    std::size_t depth = 1;
    for (; !reader.isAt(TokenKind::End); reader.advance())
    {
        depth += static_cast<std::size_t>(reader.isAt('{'));
        depth -= static_cast<std::size_t>(reader.isAt('}'));
        if (depth == 0)
        {
            break;
        }
        const Token name = reader.peek();
        const std::string_view text = reader.spelling(name);
        const bool canBeName = name.kind == TokenKind::BlockNumber ||
                               (name.kind == TokenKind::Word && text != "true" && text != "false");
        std::size_t after = 1;
        if (canBeName && reader.isAt('(', 1))
        {
            ++after;
            while (!reader.isAt(')', after) && reader.peek(after).kind != TokenKind::End)
            {
                // A label holds types and names, and at most the parentheses of `ptr(1)`.
                const bool isAddressSpace =
                    reader.isAt('(', after) && reader.peek(after + 1).kind == TokenKind::Number;
                after += isAddressSpace ? std::size_t{3} : std::size_t{1};
            }
            ++after;
        }
        if (!canBeName || !reader.isAt(':', after) || text == "floating")
        {
            continue;
        }
        const Block block = isFirst ? function.addEntry() : function.addBlock();
        if (!blocks.insert(text, block).inserted)
        {
            return reader.fail(name, std::format("block `{}` is defined twice", text));
        }
        labels.insert(static_cast<std::uint32_t>(reader.position), block);
        if (name.kind == TokenKind::Word)
        {
            function.setName(block, text);
        }
        if (reader.isAt('(', 1))
        {
            if (isFirst)
            {
                return reader.fail(name, "the parameters of the first block are those of the "
                                         "function and stand only there");
            }
            reader.advance();
            do
            {
                reader.advance();
                const std::optional<Type> type = reader.readType();
                if (!type)
                {
                    return false;
                }
                if (!reader.isAt(TokenKind::Local))
                {
                    return reader.failExpecting("the name of a parameter");
                }
                if (!define(reader.peek(), function.addParameter(block, *type)))
                {
                    return false;
                }
                reader.advance();
            }
            while (reader.isAt(','));
            if (!reader.isAt(')'))
            {
                return reader.failExpecting("`,` or `)`");
            }
        }
        isFirst = false;
    }
    reader.position = start;
    return !isFirst || reader.failExpecting("a block, such as `entry:`");
}

bool FunctionParser::readSlots()
{
    while (reader.acceptWord("slot"))
    {
        const Token name = reader.peek();
        if (!reader.isAt(TokenKind::Local))
        {
            return reader.failExpecting("the name of the stack slot");
        }
        reader.advance();
        std::uint64_t size = 0;
        std::uint64_t alignment = 1;
        if (!reader.readCount(size, function.module().layout().largestObjectSize()) ||
            (reader.acceptWord("align") && !reader.readAlignment(alignment)) ||
            !define(name, function.addSlot(size, alignment)))
        {
            return false;
        }
    }
    if (reader.isAtWord("floating") && reader.isAt(':', 1))
    {
        reader.advance();
        reader.advance();
        return true;
    }
    return labels.contains(static_cast<std::uint32_t>(reader.position)) ||
           reader.failExpecting("a block, such as `entry:`");
}

bool FunctionParser::readBlockStart()
{
    current = *labels.find(static_cast<std::uint32_t>(reader.position));
    while (!reader.isAt(':'))
    {
        reader.advance();
    }
    reader.advance();
    return true;
}

bool FunctionParser::define(const Token& name, Value value)
{
    const std::string_view text = reader.spelling(name).substr(1);
    if (!values.insert(text, value).inserted)
    {
        return reader.fail(name, std::format("`%{}` is defined twice", text));
    }
    if (text[0] < '0' || text[0] > '9')
    {
        function.setName(value, text);
    }
    return true;
}

bool FunctionParser::resolveFixups()
{
    bool isComplete = true;
    for (const Fixup& fixup : waiting)
    {
        const Value* value = values.find(reader.spelling(fixup.name).substr(1));
        if (value != nullptr)
        {
            function.setOperand(fixup.instruction, fixup.operand, *value);
        }
        else
        {
            isComplete = reader.fail(
                fixup.name, std::format("`{}` is not defined", reader.spelling(fixup.name)));
        }
    }
    return isComplete;
}

// Instructions

bool FunctionParser::readInstruction()
{
    SmallVector<Token, 4> names;
    if (reader.isAt(TokenKind::Local))
    {
        while (true)
        {
            if (!reader.isAt(TokenKind::Local))
            {
                return reader.failExpecting("the name of a result");
            }
            names.push(reader.peek());
            reader.advance();
            if (!reader.accept(','))
            {
                break;
            }
        }
        if (!reader.readPunctuation('='))
        {
            return false;
        }
    }

    const Token start = reader.peek();
    Draft draft;
    if (!readOperationName(draft.info) || !readOperands(draft))
    {
        return false;
    }
    const OperationInfo& operation = operationInfo(draft.info.opcode);
    if (current.isValid() ? function.terminator(current).isValid() : !operation.isPure())
    {
        return reader.fail(start, current.isValid()
                                      ? "the block already ended before this instruction"
                                      : "only pure operations can float");
    }
    const std::size_t resultCount = draft.results.size() + operation.resultCount();
    if (names.size() != resultCount)
    {
        return reader.fail(start, std::format("this operation has {} result{}, but {} {} named",
                                              resultCount, resultCount == 1 ? "" : "s",
                                              names.size(), names.size() == 1 ? "is" : "are"));
    }

    Instruction instruction;
    if (draft.info.opcode == Opcode::Shuffle)
    {
        instruction = function.createShuffle(draft.info.type, draft.operands[0], draft.operands[1],
                                             draft.lanes);
    }
    else
    {
        const std::span<const Value> all = draft.operands;
        SmallVector<TargetOperands, 4> targets;
        for (std::size_t index = 0; index < draft.targets.size(); ++index)
        {
            const Draft::Target& target = draft.targets[index];
            const std::size_t end = index + 1 < draft.targets.size()
                                        ? draft.targets[index + 1].firstArgument
                                        : all.size();
            targets.push(
                {.block = target.block,
                 .arguments = all.subspan(target.firstArgument, end - target.firstArgument),
                 .caseValue = target.caseValue,
                 .weight = target.weight});
        }
        const std::size_t ownOperands =
            draft.targets.empty() ? all.size() : draft.targets[0].firstArgument;
        instruction = function.create(draft.info, all.first(ownOperands), targets, draft.results);
    }
    if (current.isValid())
    {
        function.append(current, instruction);
    }
    const Token& last = reader.tokens[reader.position - 1];
    SourceLocation location = reader.locationOf(names.empty() ? start : names[0]);
    location.length = last.offset + last.length - location.offset;
    function.setLocation(instruction, location);

    for (Fixup& fixup : draft.fixups)
    {
        fixup.instruction = instruction;
        waiting.push(fixup);
    }
    for (std::size_t index = 0; index < names.size(); ++index)
    {
        if (!define(names[index], function.results(instruction)[index]))
        {
            return false;
        }
    }
    return true;
}

// Reads the name of an operation, its type and its flags, such as `add.<4>i32.nuw`. The lexer
// keeps the parts together as far as they are letters, digits and dots.
bool FunctionParser::readOperationName(InstructionInfo& info)
{
    const Token token = reader.peek();
    const std::string_view text = reader.spelling(token);
    if (token.kind != TokenKind::Word)
    {
        return reader.failExpecting("an instruction or a block");
    }
    if (text.ends_with('.') && reader.isAt('<', 1) && reader.touchesPrevious(1))
    {
        return readTypedName(info, text.substr(0, text.size() - 1));
    }
    // Look for a part that names a type. The first part never does.
    for (std::size_t dot = text.find('.'); dot != std::string_view::npos;
         dot = text.find('.', dot + 1))
    {
        const std::size_t end = std::min(text.find('.', dot + 1), text.size());
        if (scalarTypeFromName(text.substr(dot + 1, end - dot - 1)))
        {
            return readTypedName(info, text.substr(0, dot));
        }
    }
    // Without a type, the flags are whatever follows the longest known name.
    for (std::size_t end = text.size(); end != std::string_view::npos && end != 0;
         end = text.rfind('.', end - 1))
    {
        if (const std::optional<NamedOperation> found = findOperation(text.substr(0, end)))
        {
            info.opcode = found->opcode;
            info.detail = found->detail;
            const TypeClass typeClass = operationInfo(info.opcode).typeClass;
            if (typeClass == TypeClass::Pointer)
            {
                info.type = Type::pointer();
            }
            else if (typeClass != TypeClass::None)
            {
                return reader.fail(
                    token, std::format("`{0}` needs a type, such as `{0}.{1}`", text.substr(0, end),
                                       typeClass == TypeClass::Float ? "f64" : "i32"));
            }
            if (!readFlags(info, text.substr(end)))
            {
                return false;
            }
            reader.advance();
            return true;
        }
    }
    return reader.fail(token, std::format("there is no operation `{}`", text));
}

// The current token starts with `name`, and a type follows it.
bool FunctionParser::readTypedName(InstructionInfo& info, std::string_view name)
{
    const Token token = reader.peek();
    const std::optional<NamedOperation> found = findOperation(name);
    if (!found)
    {
        return reader.fail(token, std::format("there is no operation `{}`", name));
    }
    info.opcode = found->opcode;
    info.detail = found->detail;

    std::string_view rest = reader.spelling(token).substr(name.size() + 1);
    std::uint64_t lanes = 0;
    bool isScalable = false;
    if (rest.empty())
    {
        reader.advance();
        reader.advance();
        std::string_view digits = reader.spelling(reader.peek());
        isScalable = digits.ends_with('n');
        digits.remove_suffix(isScalable ? 1 : 0);
        constexpr std::size_t mostDigits = 9;
        const bool isNumber = !digits.empty() && digits.size() <= mostDigits &&
                              std::ranges::all_of(digits, [](char character)
        { return character >= '0' && character <= '9'; });
        for (const char digit : isNumber ? digits : std::string_view())
        {
            lanes = lanes * 10 + static_cast<std::uint64_t>(digit - '0');
        }
        if (lanes == 0)
        {
            return reader.failExpecting("a number of lanes, such as `4` or `4n`");
        }
        reader.advance();
        if (!reader.readPunctuation('>'))
        {
            return false;
        }
        rest = reader.spelling(reader.peek());
    }
    const std::size_t end = std::min(rest.find('.'), rest.size());
    const std::optional<Type> element = scalarTypeFromName(rest.substr(0, end));
    if (!element || !reader.isAt(TokenKind::Word))
    {
        return reader.failExpecting("the type of the lanes");
    }
    Type type = *element;
    std::string_view flags = rest.substr(end);
    reader.advance();
    if (type.isPointer() && flags.empty())
    {
        if (!reader.readAddressSpace(type))
        {
            return false;
        }
        if (reader.isAt(TokenKind::Word) && reader.touchesPrevious(0) &&
            reader.spelling(reader.peek()).starts_with('.'))
        {
            flags = reader.spelling(reader.peek());
            reader.advance();
        }
    }
    info.type =
        lanes == 0 ? type : Type::vector(type, static_cast<std::uint32_t>(lanes), isScalable);
    if (!acceptsType(operationInfo(info.opcode), info.type))
    {
        return reader.fail(
            token, std::format("`{}` does not work on the type `{}`", name, info.type.toString()));
    }
    return readFlags(info, flags);
}

// `names` is empty or starts with a dot.
bool FunctionParser::readFlags(InstructionInfo& info, std::string_view names)
{
    while (!names.empty())
    {
        names.remove_prefix(1);
        const std::size_t end = std::min(names.find('.'), names.size());
        const std::string_view name = names.substr(0, end);
        const std::optional<Flags> flag = findFlag(name);
        if (!flag || !operationInfo(info.opcode).flags.contains(*flag))
        {
            return reader.fail(reader.peek(),
                               std::format("`{}` has no flag `{}`",
                                           operationName(info.opcode, info.detail), name));
        }
        info.flags |= *flag;
        names.remove_prefix(end);
    }
    return true;
}

bool FunctionParser::readOperands(Draft& draft)
{
    const OperationInfo& operation = operationInfo(draft.info.opcode);
    if (isCall(draft.info.opcode))
    {
        return readCall(draft);
    }
    if (operation.has(Trait::Variable))
    {
        return readEnd(draft);
    }
    for (std::size_t index = 0; index < operation.operandCount(); ++index)
    {
        const Type expected =
            typeForRule(operation.operands[index], draft.info.type, function.pointerBits());
        if ((index != 0 && !reader.readPunctuation(',')) || !readOperand(draft, expected))
        {
            return false;
        }
    }
    return readDetails(draft);
}

bool FunctionParser::readCall(Draft& draft)
{
    const Opcode opcode = draft.info.opcode;
    const Signature* signature = nullptr;
    if (isIndirectCall(opcode))
    {
        if (!reader.acceptWord("fn"))
        {
            return reader.failExpecting("the signature, such as `fn(i32) -> i32 at %pointer(1)`");
        }
        const std::optional<Signature> given = reader.readSignature();
        if (!given)
        {
            return false;
        }
        const SignatureHandle handle = function.addSignature(*given);
        draft.info.immediate = handle.index();
        signature = &function.signature(handle);
        if (!reader.acceptWord("at"))
        {
            return reader.failExpecting("`at` and the pointer to call");
        }
        if (!readOperand(draft, {}))
        {
            return false;
        }
    }
    else
    {
        const Token name = reader.peek();
        const std::optional<std::string> text = reader.readSymbolName();
        if (!text)
        {
            return false;
        }
        const Symbol symbol = function.module().find(*text);
        const Function* callee = symbol.isValid() ? function.module().function(symbol) : nullptr;
        if (callee == nullptr)
        {
            return reader.fail(name, std::format("`{}` is not {}", reader.spelling(name),
                                                 symbol.isValid() ? "a function" : "defined"));
        }
        draft.info.immediate = symbol.index();
        signature = &callee->signature();
    }

    if (!reader.readPunctuation('('))
    {
        return false;
    }
    for (std::size_t index = 0; !reader.isAt(')'); ++index)
    {
        if ((index != 0 && !reader.readPunctuation(',')) ||
            !readOperand(draft, argumentType(*signature, index)))
        {
            return false;
        }
    }
    reader.advance();
    if (opcode == Opcode::Call || opcode == Opcode::CallIndirect)
    {
        draft.results.append(signature->results);
    }
    return !isInvoke(opcode) ||
           (reader.readPunctuation(',') && readTarget(draft, signature->results.size()) &&
            reader.readPunctuation(',') && readTarget(draft, 1));
}

// Reads the operands of an operation that ends its block and is not a call.
bool FunctionParser::readEnd(Draft& draft)
{
    const std::span<const Type> results = function.signature().results;
    switch (draft.info.opcode)
    {
    case Opcode::Jump: // Both forms are written `br`.
        if (isAtBlockName())
        {
            return readTarget(draft);
        }
        draft.info.opcode = Opcode::Branch;
        return readOperand(draft, Type::boolean()) && reader.readPunctuation(',') &&
               readTarget(draft) && reader.readPunctuation(',') && readTarget(draft);
    case Opcode::Switch:
        if (!readOperand(draft, draft.info.type) || !reader.readPunctuation(',') ||
            !readTarget(draft))
        {
            return false;
        }
        while (reader.accept(','))
        {
            const std::optional<Value> value = readConstant(draft.info.type);
            if (!value || !reader.readPunctuation(':') || !readTarget(draft, 0, *value))
            {
                return false;
            }
        }
        return true;
    default:
        break;
    }
    // Whatever starts a new line of code after a `ret` is not one of its values. Without a type,
    // `splat` is a constant.
    const std::string_view next = reader.spelling(reader.peek());
    const bool isCode = reader.isAt(TokenKind::BlockNumber) || reader.isAt('}') ||
                        reader.isAt(TokenKind::End) ||
                        labels.contains(static_cast<std::uint32_t>(reader.position)) ||
                        (reader.isAt(TokenKind::Word) && next != "splat" &&
                         findOperation(next).has_value());
    const bool hasValues = !isCode;
    for (std::size_t index = 0; hasValues && (index == 0 || reader.accept(',')); ++index)
    {
        if (!readOperand(draft, index < results.size() ? results[index] : Type()))
        {
            return false;
        }
    }
    return true;
}

// Reads what follows the operands.
bool FunctionParser::readDetails(Draft& draft)
{
    InstructionInfo& info = draft.info;
    switch (info.opcode)
    {
    case Opcode::PtrAdd:
        info.immediate = 1;
        if (reader.accept('*') &&
            !reader.readCount(info.immediate, function.module().layout().largestObjectSize()))
        {
            return false;
        }
        break;
    case Opcode::FClass:
        if (!readClasses(draft))
        {
            return false;
        }
        break;
    case Opcode::Shuffle:
        if (!readLanes(draft))
        {
            return false;
        }
        break;
    case Opcode::Fence:
        return readOrdering(info.ordering);
    case Opcode::AtomicLoad:
    case Opcode::AtomicStore:
    case Opcode::AtomicRmw:
        return reader.readPunctuation(',') && readOrdering(info.ordering);
    case Opcode::AtomicCas:
        return reader.readPunctuation(',') && readOrdering(info.ordering) &&
               reader.readPunctuation(',') && readOrdering(info.failureOrdering);
    case Opcode::Trap:
    {
        const std::span<const std::string_view> names = detailNames(DetailKind::TrapReason);
        const auto found = std::ranges::find(names, reader.spelling(reader.peek()));
        if (found == names.end())
        {
            return reader.failExpecting("a reason, such as `explicit` or `bounds`");
        }
        info.detail = static_cast<std::uint8_t>(found - names.begin());
        reader.advance();
        break;
    }
    case Opcode::TlsAddr:
    {
        const Token name = reader.peek();
        const std::optional<std::string> text = reader.readSymbolName();
        if (!text)
        {
            return false;
        }
        const Symbol symbol = function.module().find(*text);
        if (!symbol.isValid())
        {
            return reader.fail(name, std::format("`{}` is not defined", reader.spelling(name)));
        }
        info.immediate = symbol.index();
        break;
    }
    default:
        break;
    }
    if (operationInfo(info.opcode).has(Trait::HasAlignment))
    {
        std::uint64_t alignment = defaultAlignment(info, function.module().layout());
        if (reader.isAt(',') && reader.spelling(reader.peek(1)) == "align")
        {
            reader.advance();
            reader.advance();
            if (!reader.readAlignment(alignment))
            {
                return false;
            }
        }
        info.alignmentLog2 = static_cast<std::uint8_t>(std::countr_zero(alignment));
    }
    return true;
}

bool FunctionParser::readClasses(Draft& draft)
{
    if (!reader.readPunctuation(','))
    {
        return false;
    }
    do
    {
        const std::span<const std::string_view> names = floatClassNames();
        const auto found = std::ranges::find(names, reader.spelling(reader.peek()));
        if (found == names.end())
        {
            return reader.failExpecting("a class, such as `qnan` or `posinf`");
        }
        draft.info.immediate |= std::uint64_t{1} << (found - names.begin());
        reader.advance();
    }
    while (reader.accept('|'));
    return true;
}

bool FunctionParser::readLanes(Draft& draft)
{
    if (!reader.readPunctuation(',') || !reader.readPunctuation('['))
    {
        return false;
    }
    do
    {
        std::uint64_t lane = PoisonLane;
        if (!reader.acceptWord("_") && !reader.readCount(lane, PoisonLane - 1))
        {
            return false;
        }
        draft.lanes.push(static_cast<std::uint32_t>(lane));
    }
    while (reader.accept(','));
    return reader.readPunctuation(']');
}

bool FunctionParser::readOrdering(Ordering& ordering)
{
    const std::span<const std::string_view> names = orderingNames();
    const auto found = std::ranges::find(names, reader.spelling(reader.peek()));
    if (found == names.end())
    {
        return reader.failExpecting("an ordering, such as `relaxed` or `seqcst`");
    }
    ordering = static_cast<Ordering>(found - names.begin());
    reader.advance();
    return true;
}

// Blocks

Block FunctionParser::findBlock(const Token& token) const
{
    const Block* block = blocks.find(reader.spelling(token));
    return block != nullptr ? *block : Block();
}

// Tells `br next` from `br %condition, yes, no`.
bool FunctionParser::isAtBlockName() const
{
    return reader.isAt(TokenKind::BlockNumber) ||
           (reader.isAt(TokenKind::Word) &&
            (findBlock(reader.peek()).isValid() ||
             (!reader.isAtType() && !reader.isAtWord("true") && !reader.isAtWord("false") &&
              !reader.isAtWord("poison"))));
}

// The instruction itself provides the first `implicitArguments` parameters of the block.
bool FunctionParser::readTarget(Draft& draft, std::size_t implicitArguments, Value caseValue)
{
    const Token name = reader.peek();
    const Block block = findBlock(name);
    if (!block.isValid())
    {
        return name.kind == TokenKind::Word || name.kind == TokenKind::BlockNumber
                   ? reader.fail(name,
                                 std::format("block `{}` is not defined", reader.spelling(name)))
                   : reader.failExpecting("the name of a block");
    }
    reader.advance();
    Draft::Target& target = draft.targets.emplace(block, draft.operands.size(), caseValue, 0U);
    // The next line may start with a parenthesis only after a mistake.
    if (reader.accept('('))
    {
        const std::span<const Value> parameters = function.parameters(block);
        for (std::size_t index = implicitArguments; !reader.isAt(')'); ++index)
        {
            if ((index != implicitArguments && !reader.readPunctuation(',')) ||
                !readOperand(draft,
                             index < parameters.size() ? function.type(parameters[index]) : Type()))
            {
                return false;
            }
        }
        reader.advance();
    }
    if (reader.isAtWord("weight") && reader.peek(1).kind == TokenKind::Number)
    {
        reader.advance();
        std::uint64_t weight = 0;
        if (!reader.readCount(weight, 0xffffffff))
        {
            return false;
        }
        target.weight = static_cast<std::uint32_t>(weight);
    }
    return true;
}

// Operands

bool FunctionParser::readOperand(Draft& draft, Type expected)
{
    if (reader.isAt(TokenKind::Local))
    {
        const Token name = reader.peek();
        reader.advance();
        const Value* value = values.find(reader.spelling(name).substr(1));
        if (value == nullptr)
        {
            draft.fixups.push({.instruction = {},
                               .operand = static_cast<std::uint32_t>(draft.operands.size()),
                               .name = name});
        }
        draft.operands.push(value != nullptr ? *value : Value());
        return true;
    }
    const std::optional<Value> constant = readConstant(expected);
    draft.operands.push(constant.value_or(Value()));
    return constant.has_value();
}

std::optional<Value> FunctionParser::readConstant(Type expected)
{
    if (reader.isAtType())
    {
        const std::optional<Type> type = reader.readType();
        if (!type)
        {
            return std::nullopt;
        }
        expected = *type;
    }
    if (!expected.isValid() && (reader.isAtWord("true") || reader.isAtWord("false")))
    {
        expected = Type::boolean();
    }
    if (!expected.isValid())
    {
        if (!reader.isAtWord("null") && !reader.isAt(TokenKind::Global))
        {
            reader.failExpecting(reader.isAt(TokenKind::Number)
                                     ? "a type before this constant, such as `i32`"
                                     : "an operand");
            return std::nullopt;
        }
        expected = Type::pointer();
    }
    return expected.isVector() ? readVectorConstant(expected) : readScalarConstant(expected);
}

std::optional<Value> FunctionParser::readVectorConstant(Type type)
{
    if (reader.acceptWord("poison"))
    {
        return function.poison(type);
    }
    if (reader.acceptWord("splat"))
    {
        const std::optional<Value> lane = readScalarConstant(type.element());
        return lane ? std::optional(function.splatConstant(type, *lane)) : std::nullopt;
    }
    const Token start = reader.peek();
    if (type.isScalable() || !reader.accept('<'))
    {
        reader.failExpecting(type.isScalable() ? "a value or a constant such as `splat 1`"
                                               : "a value or a constant such as `<1, 2>`");
        return std::nullopt;
    }
    SmallVector<Value, 16> lanes;
    do
    {
        const std::optional<Value> lane = readScalarConstant(type.element());
        if (!lane)
        {
            return std::nullopt;
        }
        lanes.push(*lane);
    }
    while (reader.accept(','));
    if (!reader.readPunctuation('>'))
    {
        return std::nullopt;
    }
    if (lanes.size() != type.laneCount())
    {
        reader.fail(start, std::format("got {} lanes, but `{}` has {}", lanes.size(),
                                       type.toString(), type.laneCount()));
        return std::nullopt;
    }
    return function.vectorConstant(type, lanes);
}

std::optional<Value> FunctionParser::readScalarConstant(Type type)
{
    if (reader.acceptWord("poison"))
    {
        return function.poison(type);
    }
    if (type.isInt())
    {
        const std::optional<WideInt> value = reader.readInt(type);
        return value ? std::optional(function.intConstant(type, *value)) : std::nullopt;
    }
    if (type.isFloat())
    {
        const std::optional<FloatValue> value = reader.readFloat(type);
        return value ? std::optional(function.floatConstant(type, *value)) : std::nullopt;
    }
    if (reader.acceptWord("null"))
    {
        return function.nullPointer(type);
    }
    const Token name = reader.peek();
    const std::optional<std::string> text = reader.readSymbolName();
    if (!text)
    {
        return std::nullopt;
    }
    const Symbol symbol = function.module().find(*text);
    if (!symbol.isValid())
    {
        reader.fail(name, std::format("`{}` is not defined", reader.spelling(name)));
        return std::nullopt;
    }
    if (type != Type::pointer())
    {
        reader.fail(name, "functions and globals live in address space 0");
        return std::nullopt;
    }
    return function.address(symbol);
}

} // namespace blitz::lil
