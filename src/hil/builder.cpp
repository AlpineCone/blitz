#include "blitz/hil/builder.hpp"

#include <algorithm>
#include <format>
#include <string>

namespace blitz::hil
{
namespace
{

[[nodiscard]] CodeBuilder& builderOf(const Operand& left, const Operand& right)
{
    CodeBuilder* const code = left.builder() != nullptr ? left.builder() : right.builder();
    check(code != nullptr, "an operation needs a `Value`");
    return *code;
}

[[nodiscard]] Value combine(BinaryOperator operation, const Operand& left, const Operand& right)
{
    CodeBuilder& code = builderOf(left, right);
    const Node first = left.node(code);
    return {code, code.nodeBuilder().binary(operation, first, right.node(code))};
}

[[nodiscard]] Value compare(Comparison comparison, const Operand& left, const Operand& right)
{
    CodeBuilder& code = builderOf(left, right);
    const Node first = left.node(code);
    return {code, code.nodeBuilder().compare(comparison, first, right.node(code))};
}

void update(const Value& place, BinaryOperator operation, const Operand& value)
{
    CodeBuilder& code = place.builder();
    code.addStatement(code.nodeBuilder().update(operation, place.node(), value.node(code)));
}

} // namespace

// Values

Type Value::type() const
{
    return code->nodeBuilder().typeOf(content);
}

Value Value::member(std::string_view name) const
{
    return {*code, code->nodeBuilder().member(content, code->intern(name))};
}

Value Value::member(std::size_t position) const
{
    return {*code, code->nodeBuilder().member(content, position)};
}

Value Value::operator[](const Operand& index) const
{
    return {*code, code->nodeBuilder().element(content, index.node(*code))};
}

Value Value::slice(const Operand& start, const Operand& end) const
{
    const Node first = start.node(*code);
    return {*code, code->nodeBuilder().slice(content, first, end.node(*code))};
}

Value Value::sliceFrom(const Operand& start) const
{
    return {*code, code->nodeBuilder().slice(content, start.node(*code), {})};
}

Value Value::operator*() const
{
    return {*code, code->nodeBuilder().dereference(content)};
}

Value Value::address() const
{
    return {*code, code->nodeBuilder().addressOf(content)};
}

Value Value::as(Type type) const
{
    return {*code, code->nodeBuilder().convert(Conversion::As, type, content)};
}

Value Value::truncate(Type type) const
{
    return {*code, code->nodeBuilder().convert(Conversion::Truncate, type, content)};
}

Value Value::bitCast(Type type) const
{
    return {*code, code->nodeBuilder().convert(Conversion::Bitcast, type, content)};
}

Value Value::pointerCast(Type type) const
{
    return {*code, code->nodeBuilder().convert(Conversion::Pointer, type, content)};
}

Value Value::operator-() const
{
    return {*code, code->nodeBuilder().unary(UnaryOperator::Negate, content)};
}

Value Value::operator~() const
{
    return {*code, code->nodeBuilder().unary(UnaryOperator::Invert, content)};
}

Value Value::operator!() const
{
    return {*code, code->nodeBuilder().unary(UnaryOperator::Not, content)};
}

void Value::set(const Operand& value) const
{
    code->addStatement(code->nodeBuilder().assign(content, value.node(*code)));
}

void Value::operator+=(const Operand& value) const
{
    update(*this, BinaryOperator::Add, value);
}

void Value::operator-=(const Operand& value) const
{
    update(*this, BinaryOperator::Subtract, value);
}

void Value::operator*=(const Operand& value) const
{
    update(*this, BinaryOperator::Multiply, value);
}

void Value::operator/=(const Operand& value) const
{
    update(*this, BinaryOperator::Divide, value);
}

void Value::operator%=(const Operand& value) const
{
    update(*this, BinaryOperator::Remainder, value);
}

void Value::operator&=(const Operand& value) const
{
    update(*this, BinaryOperator::And, value);
}

void Value::operator|=(const Operand& value) const
{
    update(*this, BinaryOperator::Or, value);
}

void Value::operator^=(const Operand& value) const
{
    update(*this, BinaryOperator::Xor, value);
}

void Value::operator<<=(const Operand& value) const
{
    update(*this, BinaryOperator::ShiftLeft, value);
}

void Value::operator>>=(const Operand& value) const
{
    update(*this, BinaryOperator::ShiftRight, value);
}

// Operands

CodeBuilder* Operand::builder() const
{
    const Value* const value = std::get_if<Value>(&content);
    return value != nullptr ? &value->builder() : nullptr;
}

Node Operand::node(CodeBuilder& code) const
{
    NodeBuilder& nodes = code.nodeBuilder();
    if (const Value* const value = std::get_if<Value>(&content))
    {
        check(&value->builder() == &code, "a `Value` only works in its own function");
        return value->node();
    }
    if (const Symbol* const symbol = std::get_if<Symbol>(&content))
    {
        return nodes.symbol(*symbol);
    }
    if (const Integer* const number = std::get_if<Integer>(&content))
    {
        // The highest bit is not a sign, unless the number is negative.
        const WideInt bits = WideInt(64, number->bits);
        return nodes.integer(number->isNegative ? bits : bits.resize(65, Signedness::Unsigned));
    }
    if (const bool* const value = std::get_if<bool>(&content))
    {
        return nodes.boolean(*value);
    }
    if (const double* const value = std::get_if<double>(&content))
    {
        return nodes.floating(FloatValue::fromHost(*value));
    }
    if (const std::string_view* const text = std::get_if<std::string_view>(&content))
    {
        return nodes.text(*text);
    }
    return nodes.null();
}

Value operator+(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Add, left, right);
}

Value operator-(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Subtract, left, right);
}

Value operator*(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Multiply, left, right);
}

Value operator/(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Divide, left, right);
}

Value operator%(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Remainder, left, right);
}

Value operator&(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::And, left, right);
}

Value operator|(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Or, left, right);
}

Value operator^(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::Xor, left, right);
}

Value operator<<(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::ShiftLeft, left, right);
}

Value operator>>(const Operand& left, const Operand& right)
{
    return combine(BinaryOperator::ShiftRight, left, right);
}

Value operator==(const Operand& left, const Operand& right)
{
    return compare(Comparison::Equal, left, right);
}

Value operator!=(const Operand& left, const Operand& right)
{
    return compare(Comparison::NotEqual, left, right);
}

Value operator<(const Operand& left, const Operand& right)
{
    return compare(Comparison::Less, left, right);
}

Value operator<=(const Operand& left, const Operand& right)
{
    return compare(Comparison::LessEqual, left, right);
}

Value operator>(const Operand& left, const Operand& right)
{
    return compare(Comparison::Greater, left, right);
}

Value operator>=(const Operand& left, const Operand& right)
{
    return compare(Comparison::GreaterEqual, left, right);
}

Value operator&&(const Operand& left, const Operand& right)
{
    CodeBuilder& code = builderOf(left, right);
    const Node first = left.node(code);
    return {code, code.nodeBuilder().logicalAnd(first, right.node(code))};
}

Value operator||(const Operand& left, const Operand& right)
{
    CodeBuilder& code = builderOf(left, right);
    const Node first = left.node(code);
    return {code, code.nodeBuilder().logicalOr(first, right.node(code))};
}

// Code

namespace
{

[[nodiscard]] Body& bodyOf(Module& module, Symbol symbol)
{
    Function* const function = module.function(symbol);
    return function != nullptr ? function->body : module.global(symbol)->body;
}

[[nodiscard]] Type resultOf(const Module& module, Symbol symbol)
{
    const Function* const function = module.function(symbol);
    return function != nullptr ? module.types.element(function->type) : Type();
}

} // namespace

CodeBuilder::CodeBuilder(Module& owner, Symbol target, Diagnostics& messages)
    : module(owner), symbol(target),
      nodes(owner, bodyOf(owner, target), resultOf(owner, target), messages)
{
    check(!bodyOf(owner, target).root.isValid(), "a function or global is only defined once");
    nodes.setContext(std::format("in `{}`", owner.name(target)));
    openBlocks.emplace_back();
}

void CodeBuilder::finish()
{
    check(openBlocks.size() == 1, "all blocks have to be complete");
    if (Function* const function = module.function(symbol))
    {
        function->body.root = nodes.block(openBlocks[0]);
    }
    else if (!openBlocks[0].empty())
    {
        nodes.error("an initial value cannot have statements; call a function instead");
    }
}

Value CodeBuilder::parameter(std::size_t position)
{
    const Function* const function = module.function(symbol);
    const bool exists =
        function != nullptr && position < module.types.members(function->type).size();
    return exists ? value(Local(position))
                  : Value(*this, nodes.error(std::format("there is no parameter {}", position)));
}

Value CodeBuilder::value(const Operand& operand, Type type)
{
    const Node node = operand.node(*this);
    return {*this, type.isValid() ? nodes.coerce(node, type) : node};
}

Value CodeBuilder::zero(Type type)
{
    return {*this, nodes.zero(type)};
}

Value CodeBuilder::uninit()
{
    return {*this, nodes.uninit()};
}

Value CodeBuilder::make(Type type, ListView<Operand> values)
{
    return {*this, nodes.make(type, nodesOf(values))};
}

Value CodeBuilder::caseOf(Type type, std::string_view name, ListView<Operand> values)
{
    return {*this, nodes.caseOf(type, intern(name), nodesOf(values))};
}

Value CodeBuilder::call(const Operand& function, ListView<Operand> arguments)
{
    const Node target = function.node(*this);
    return {*this, nodes.call(target, nodesOf(arguments))};
}

Value CodeBuilder::select(const Operand& condition, const Operand& whenTrue,
                          const Operand& whenFalse)
{
    const Node chosen = condition.node(*this);
    const Node first = whenTrue.node(*this);
    return {*this, nodes.select(chosen, first, whenFalse.node(*this))};
}

Value CodeBuilder::rule(RuleKind kind, const Operand& operand)
{
    return {*this, nodes.rule(kind, operand.node(*this))};
}

Value CodeBuilder::builtin(BuiltinKind kind, ListView<Operand> operands,
                           ListView<lil::Ordering> orders)
{
    return {*this, nodes.builtin(kind, nodesOf(operands), orders)};
}

Value CodeBuilder::tryValue(const Operand& result)
{
    return {*this, nodes.tryValue(result.node(*this))};
}

Value CodeBuilder::catchError(const Operand& result, const Operand& otherwise)
{
    const Node first = result.node(*this);
    return {*this, nodes.catchError(first, otherwise.node(*this))};
}

Value CodeBuilder::variable(std::string_view name, Type type)
{
    const Local local = nodes.addLocal(intern(name), type);
    addStatement(nodes.declare(local));
    return value(local);
}

Value CodeBuilder::variable(std::string_view name, Type type, const Operand& initial)
{
    const Node start = initial.node(*this);
    const Local local = nodes.addLocal(intern(name), type);
    addStatement(nodes.declare(local, start));
    return value(local);
}

Value CodeBuilder::let(std::string_view name, const Operand& operand)
{
    const Node start = nodes.settle(operand.node(*this));
    const Local local = nodes.addLocal(intern(name), nodes.typeOf(start), true);
    if (!nodes.isInvalid(start))
    {
        addStatement(nodes.declare(local, start));
    }
    return value(local);
}

void CodeBuilder::run(const Operand& call)
{
    addStatement(nodes.statement(call.node(*this)));
}

void CodeBuilder::ret()
{
    addStatement(nodes.returnValue());
}

void CodeBuilder::ret(const Operand& result)
{
    addStatement(nodes.returnValue(result.node(*this)));
}

void CodeBuilder::trap()
{
    addStatement(nodes.statement(nodes.builtin(BuiltinKind::Trap, {})));
}

Node CodeBuilder::onlyStatement(Node block)
{
    const auto statements = nodes.partsOf(block);
    if (statements.size() == 1)
    {
        const NodeKind kind = nodes.data(statements[0]).kind;
        if (kind < NodeKind::Block || kind == NodeKind::Assign || kind == NodeKind::Update)
        {
            return statements[0];
        }
    }
    return nodes.error("the step of a loop is one assignment or call");
}

CodeBuilder::Checked CodeBuilder::checkNotNull(Node pointer)
{
    const Type type = nodes.notNullType(pointer);
    const Local local = nodes.addLocal({}, type, true);
    return {.condition = type.isValid() ? nodes.isNotNull(pointer, local) : nodes.invalid(),
            .variables = {local}};
}

CodeBuilder::Checked CodeBuilder::checkCase(Node variant, std::string_view name)
{
    variant = nodes.settle(variant);
    const Name caseName = intern(name);
    Checked checked = {.condition = {}, .variables = partsOf(nodes.typeOf(variant), caseName)};
    checked.condition = nodes.isCase(variant, caseName, checked.variables);
    return checked;
}

Loop CodeBuilder::openLoop()
{
    openLoops.push_back(nodes.addLoop());
    return openLoops.back();
}

void CodeBuilder::closeLoop(Node loop)
{
    openLoops.pop_back();
    addStatement(loop);
}

Loop CodeBuilder::currentLoop()
{
    if (openLoops.empty())
    {
        nodes.error("there is no loop here");
        return {};
    }
    return openLoops.back();
}

void CodeBuilder::breakLoop(Loop loop)
{
    if (loop.isValid())
    {
        addStatement(nodes.breakLoop(loop));
    }
}

void CodeBuilder::continueLoop(Loop loop)
{
    if (loop.isValid())
    {
        addStatement(nodes.continueLoop(loop));
    }
}

void CodeBuilder::addStatement(Node statement)
{
    openBlocks.back().push(statement);
}

Name CodeBuilder::intern(std::string_view name)
{
    return module.names.intern(name);
}

Local CodeBuilder::errorOf(Node result)
{
    const Type type = nodes.typeOf(result);
    const bool isResult = type.isValid() && module.types.kind(type) == TypeKind::ErrorResult;
    return nodes.addLocal(intern("error"), isResult ? module.types.errorSet(type) : Type(), true);
}

Type CodeBuilder::elementType(Node list) const
{
    const TypeTable& types = module.types;
    Type type = nodes.typeOf(list);
    if (type.isValid() && types.kind(type) == TypeKind::Pointer)
    {
        type = types.element(type);
    }
    const bool isList = type.isValid() && (types.kind(type) == TypeKind::Slice ||
                                           types.kind(type) == TypeKind::Array);
    return isList ? types.element(type) : Type();
}

SmallVector<Local, 4> CodeBuilder::partsOf(Type variant, Name name)
{
    SmallVector<Local, 4> parts;
    if (variant.isValid() && module.types.kind(variant) == TypeKind::Variant)
    {
        const auto cases = module.types.variantCases(variant);
        const auto found = std::ranges::find(cases, name, &VariantCase::name);
        const auto position = static_cast<std::uint64_t>(found - cases.begin());
        // An unknown name is reported when the case is made.
        const SmallVector<Type, 4> types =
            found != cases.end() ? nodes.partTypes(variant, position) : SmallVector<Type, 4>();
        for (const Type type : types)
        {
            parts.push(nodes.addLocal(name, type, true));
        }
    }
    return parts;
}

std::vector<Value> CodeBuilder::values(std::span<const Local> locals)
{
    std::vector<Value> result;
    for (const Local local : locals)
    {
        result.push_back(value(local));
    }
    return result;
}

SmallVector<Node, 8> CodeBuilder::nodesOf(std::span<const Operand> operands)
{
    SmallVector<Node, 8> result;
    for (const Operand& operand : operands)
    {
        result.push(operand.node(*this));
    }
    return result;
}

Node Label::node(CodeBuilder& code) const
{
    const Node start = first.node(code);
    return isRange ? code.nodeBuilder().range(start, last.node(code)) : start;
}

// Modules

Name ModuleBuilder::newName(std::string_view name, SourceLocation location)
{
    if (!module.find(name).isValid())
    {
        return module.names.intern(name);
    }
    diagnostics.error(location, std::format("there is another `{}` already", name));
    // The module is never used, but building it can go on.
    std::string other(name);
    while (module.find(other).isValid())
    {
        other += "'";
    }
    return module.names.intern(other);
}

Symbol ModuleBuilder::addFunction(std::string_view name, Type result,
                                  ListView<ParameterSpec> parameters,
                                  const FunctionOptions& options, bool isExtern)
{
    SmallVector<Type, 8> parameterTypes;
    for (const ParameterSpec& parameter : parameters)
    {
        parameterTypes.push(parameter.type);
    }
    const SymbolInfo info = {.name = newName(name, options.location),
                             .linkage = options.linkage,
                             .visibility = options.visibility,
                             .isExtern = isExtern,
                             .location = options.location};
    const Symbol symbol = module.addFunction(info, module.types.function(result, parameterTypes,
                                                                         CallingConvention::Blitz,
                                                                         options.isVariadic));
    Function& function = *module.function(symbol);
    function.inlineHint = options.inlineHint;
    function.isCold = options.isCold;
    NodeBuilder nodes(module, function.body, result, diagnostics);
    nodes.setLocation(options.location);
    for (const ParameterSpec& parameter : parameters)
    {
        nodes.addLocal(module.names.intern(parameter.name), parameter.type, false, true);
    }
    return symbol;
}

Symbol ModuleBuilder::function(std::string_view name, Type result,
                               ListView<ParameterSpec> parameters, const FunctionOptions& options)
{
    if (options.isVariadic)
    {
        diagnostics.error(options.location,
                          std::format("`{}`: functions with a variable number of arguments can "
                                      "only be defined elsewhere",
                                      name));
    }
    return addFunction(name, result, parameters, options, false);
}

Symbol ModuleBuilder::externFunction(std::string_view name, Type result,
                                     ListView<ParameterSpec> parameters,
                                     const FunctionOptions& options)
{
    FunctionOptions all = options;
    all.linkage = options.linkage == Linkage::Weak ? Linkage::Weak : Linkage::Export;
    return addFunction(name, result, parameters, all, true);
}

Symbol ModuleBuilder::global(std::string_view name, Type type, const GlobalOptions& options)
{
    const SymbolInfo info = {
        .name = newName(name, options.location),
        .linkage = options.isExtern && options.linkage != Linkage::Weak ? Linkage::Export
                                                                        : options.linkage,
        .visibility = options.visibility,
        .isExtern = options.isExtern,
        .alignment = options.alignment,
        .section = options.section.empty() ? Name() : module.names.intern(options.section),
        .location = options.location};
    const Symbol symbol = module.addGlobal(info, type);
    Global& global = *module.global(symbol);
    global.isConst = options.isConst;
    global.isThreadLocal = options.isThreadLocal;
    return symbol;
}

void ModuleBuilder::initialize(Symbol global, const Operand& value)
{
    CodeBuilder code(module, global, diagnostics);
    finishGlobal(global, code, value);
}

void ModuleBuilder::finishGlobal(Symbol global, CodeBuilder& code, const Operand& value)
{
    code.finish();
    Global& target = *module.global(global);
    target.body.root = code.value(value, target.type).node();
}

} // namespace blitz::hil
