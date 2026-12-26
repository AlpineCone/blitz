#include "hil/constantInteger.hpp"
#include "hil/functionLowering.hpp"
#include "hil/matchLowering.hpp"

#include <algorithm>
#include <utility>

namespace blitz::hil
{

FunctionLowering::FunctionLowering(ModuleLowering& ownOwner, const Body& source,
                                   lil::Function& target)
    : owner(ownOwner), module(ownOwner.module), types(ownOwner.module.types), body(source),
      function(target), builder(target), locals(source.localCount()), loops(source.loopCount()),
      loopAssignments(source.loopCount())
{}

void FunctionLowering::lowerFunction(Type type, const CallInterface& plan)
{
    interfacePlan = plan;
    resultType = types.element(type);
    builder.setBlock(function.addEntry());
    deadBlock = function.addBlock();
    scan(body.root);

    const auto given = function.parameters();
    std::size_t next = 0;
    const Shape& result = shapeOf(resultType);
    if (plan.result.mode == PassMode::Pointer)
    {
        resultPlace = {.address = given[next++], .alignment = result.alignment};
    }
    else if (result.isMemory)
    {
        resultPlace = temporary(resultType, 16);
    }
    const auto parameters = types.members(type);
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        const Local local(index);
        const PassPlan& pass = plan.parameters[index];
        const Shape& shape = shapeOf(parameters[index]);
        if (pass.mode == PassMode::Pointer && shape.isMemory)
        {
            // The caller made a copy for this call.
            locals[index].isDeclared = true;
            locals[index].slot = {.address = given[next++], .alignment = shape.alignment};
            continue;
        }
        declareLocal(local);
        if (pass.mode == PassMode::Leaves)
        {
            Leaves leaves;
            for (std::size_t leaf = 0; leaf < shape.leaves.size(); ++leaf)
            {
                leaves.push(given[next++]);
            }
            setLocal(local, leaves);
            continue;
        }
        Place memory;
        if (pass.mode == PassMode::Pointer)
        {
            memory = {.address = given[next++], .alignment = shape.alignment};
        }
        else
        {
            // The last piece may be larger than the rest of the struct.
            memory = temporary(parameters[index], 16);
            for (const Leaf& piece : pass.pieces)
            {
                builder.store(given[next++], moveAddress(memory.address, piece.offset), 8);
            }
        }
        if (shape.isMemory)
        {
            locals[index].slot = memory;
        }
        else
        {
            setLocal(local, loadPlace(memory, parameters[index]));
        }
    }
    if (body.root.isValid())
    {
        lowerStatement(body.root);
    }
    if (isReachable)
    {
        // The verifier made sure that there is no value to return.
        Leaves leaves;
        if (types.kind(resultType) == TypeKind::ErrorResult)
        {
            leaves.push(function.intConstant(lil::Type::integer(ErrorCodeBits), 0));
        }
        finishReturn(leaves);
    }
    finish();
}

void FunctionLowering::lowerInitializer(Type type, lil::Value address)
{
    builder.setBlock(function.addEntry());
    deadBlock = function.addBlock();
    scan(body.root);
    lowerInto(body.root, {.address = address, .alignment = shapeOf(type).alignment});
    if (isReachable)
    {
        builder.ret();
    }
    finish();
}

// Puts the rare blocks last, and removes what nothing reaches.
void FunctionLowering::finish()
{
    while (function.firstInstruction(deadBlock).isValid())
    {
        function.erase(function.firstInstruction(deadBlock));
    }
    const lil::Block last = function.addBlock();
    for (const lil::Block block : trapBlocks)
    {
        if (block.isValid())
        {
            function.moveBlock(block, last);
        }
    }
    function.removeBlock(last);
    function.removeBlock(deadBlock);
}

void FunctionLowering::declareLocal(Local local)
{
    LocalState& state = locals[local.index()];
    const Type type = body.data(local).type;
    state.isDeclared = true;
    if (isInMemory(local))
    {
        if (!state.slot.address.isValid())
        {
            state.slot = temporary(type);
        }
    }
    else if (!state.isReserved)
    {
        state.firstVariable = addVariables(shapeOf(type).leaves.size());
    }
}

void FunctionLowering::setLocal(Local local, const Leaves& leaves)
{
    storePlace(variablePlace(local), body.data(local).type, leaves);
}

void FunctionLowering::lowerScope(Node node)
{
    const std::size_t mark = defers.size();
    lowerStatement(node);
    runDefers(mark);
    defers.resize(mark);
}

void FunctionLowering::lowerStatement(Node node)
{
    if (!isReachable)
    {
        return;
    }
    builder.setLocation(body.location(node));
    const Rules outer = std::exchange(rules, {});
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    switch (item.kind)
    {
    case NodeKind::Empty:
        break;
    case NodeKind::Block:
    {
        const std::size_t mark = defers.size();
        for (const Node child : children)
        {
            lowerStatement(child);
        }
        runDefers(mark);
        defers.resize(mark);
        break;
    }
    case NodeKind::Declare:
        lowerDeclare(node);
        break;
    case NodeKind::Unpack:
        lowerUnpack(node);
        break;
    case NodeKind::Assign:
        lowerAssign(node);
        break;
    case NodeKind::Update:
        lowerUpdate(node);
        break;
    case NodeKind::If:
        lowerIf(node);
        break;
    case NodeKind::While:
    case NodeKind::For:
        lowerLoop(node);
        break;
    case NodeKind::ForEach:
        lowerForEach(node);
        break;
    case NodeKind::ForRange:
        lowerForRange(node);
        break;
    case NodeKind::Switch:
        lowerSwitch(node);
        break;
    case NodeKind::Match:
        lowerMatch(node, [&](Node content) { lowerScope(content); });
        break;
    case NodeKind::Break:
    case NodeKind::Continue:
    {
        const LoopState& loop = loops[item.number];
        runDefers(loop.deferCount);
        jumpTo(item.kind == NodeKind::Break ? *loop.atBreak : *loop.atContinue);
        break;
    }
    case NodeKind::Fallthrough:
        runDefers(caseDefers);
        jumpTo(*nextCase);
        break;
    case NodeKind::Return:
        lowerReturn(node);
        break;
    case NodeKind::Defer:
        defers.push_back(children[0]);
        break;
    default:
        if (shapeOf(item.type).isMemory)
        {
            lowerToMemory(node);
        }
        else
        {
            lowerValue(node);
        }
        break;
    }
    rules = outer;
}

void FunctionLowering::lowerDeclare(Node node)
{
    const Local local(body.data(node).number);
    const Type type = body.data(local).type;
    if (body.children(node).empty())
    {
        declareLocal(local);
        if (!isInMemory(local))
        {
            // A new round of a loop must not see the value of the last one.
            const std::size_t count = shapeOf(type).leaves.size();
            for (std::size_t leaf = 0; leaf < count; ++leaf)
            {
                setVariable(static_cast<std::uint32_t>(locals[local.index()].firstVariable + leaf),
                            {});
            }
        }
        return;
    }
    const Node value = body.child(node, 0);
    if (shapeOf(type).isMemory)
    {
        declareLocal(local);
        lowerInto(value, variablePlace(local));
        return;
    }
    const Leaves leaves = lowerValue(value);
    declareLocal(local);
    setLocal(local, leaves);
}

void FunctionLowering::lowerUnpack(Node node)
{
    const auto children = body.children(node);
    const Type tuple = typeOf(children[0]);
    if (shapeOf(tuple).isMemory)
    {
        const Place from = lowerToMemory(children[0]);
        for (std::size_t index = 1; index < children.size(); ++index)
        {
            const Local local = body.local(children[index]);
            const Type type = body.data(local).type;
            declareLocal(local);
            const Place part = partPlace(from, tuple, index - 1);
            if (shapeOf(type).isMemory)
            {
                copy(variablePlace(local), part, type, false);
            }
            else
            {
                setLocal(local, loadPlace(part, type));
            }
        }
        return;
    }
    const Leaves leaves = lowerValue(children[0]);
    std::size_t next = 0;
    for (const Node child : children.subspan(1))
    {
        const Local local = body.local(child);
        declareLocal(local);
        Leaves part;
        for (std::size_t leaf = 0; leaf < shapeOf(body.data(local).type).leaves.size(); ++leaf)
        {
            part.push(leaves[next++]);
        }
        setLocal(local, part);
    }
}

void FunctionLowering::lowerAssign(Node node)
{
    const Node target = body.child(node, 0);
    const Node value = body.child(node, 1);
    const Type type = typeOf(target);
    const Place place = lowerPlace(target);
    if (!shapeOf(type).isMemory)
    {
        storePlace(place, type, lowerValue(value));
        return;
    }
    const NodeKind kind = body.kind(value);
    if (kind == NodeKind::Zero || kind == NodeKind::Uninit)
    {
        lowerInto(value, place);
        return;
    }
    // The value may read the variable, so it is complete before the variable changes.
    const Place from = lowerToMemory(value);
    copy(place, from, type, hasPlace(value));
}

void FunctionLowering::lowerUpdate(Node node)
{
    const Node target = body.child(node, 0);
    const Node amount = body.child(node, 1);
    const auto operation = body.data(node).detailAs<BinaryOperator>();
    const Type type = typeOf(target);
    const Place place = lowerPlace(target);
    const lil::Value old = loadPlace(place, type)[0];
    lil::Value right = lowerScalar(amount);
    lil::Value result;
    if (types.kind(type) == TypeKind::Pointer)
    {
        result =
            movePointer(type, old, typeOf(amount), right, operation == BinaryOperator::Subtract);
    }
    else
    {
        if (operation >= BinaryOperator::ShiftLeft)
        {
            right = lowerShiftAmount(type, typeOf(amount), right);
        }
        result = lowerArithmetic(operation, type, old, right, body.location(node));
    }
    storePlace(place, type, {result});
}

void FunctionLowering::lowerIf(Node node)
{
    const auto children = body.children(node);
    Join whenTrue = makeJoin();
    Join whenFalse = makeJoin();
    Join end = makeJoin();
    lowerCondition(children[0], whenTrue, whenFalse);
    bind(whenTrue);
    lowerScope(children[1]);
    jumpTo(end);
    if (body.kind(children[2]) == NodeKind::Empty && end.edges.empty())
    {
        // Only one way leads on.
        bind(whenFalse);
        return;
    }
    bind(whenFalse);
    lowerScope(children[2]);
    jumpTo(end);
    bind(end);
}

void FunctionLowering::lowerLoop(Node node)
{
    const auto children = body.children(node);
    const bool isFor = body.kind(node) == NodeKind::For;
    const Loop loop(body.data(node).number);
    if (isFor)
    {
        lowerStatement(children[0]);
    }
    if (!isReachable)
    {
        return;
    }
    Join end = makeJoin();
    const LoopHeader header = openLoop(loop);
    Join inside = makeJoin();
    Join next = makeJoin();
    loops[loop.index()] = {.atBreak = &end, .atContinue = &next, .deferCount = defers.size()};
    lowerCondition(isFor ? children[1] : children[0], inside, end);
    bind(inside);
    lowerScope(isFor ? children[3] : children[1]);
    jumpTo(next);
    bind(next);
    if (isFor)
    {
        lowerStatement(children[2]);
    }
    repeatLoop(header);
    bind(end);
}

void FunctionLowering::lowerForEach(Node node)
{
    const auto children = body.children(node);
    const Loop loop(body.data(node).number);
    const Local value = body.local(children[0]);
    const Type type = typeOf(children[2]);
    const Type element = types.element(type);
    lil::Value start;
    lil::Value count;
    std::uint64_t alignment = shapeOf(element).alignment;
    if (types.kind(type) == TypeKind::Slice)
    {
        const Leaves slice = lowerValue(children[2]);
        start = slice[0];
        count = slice[1];
    }
    else
    {
        const Place array = lowerToMemory(children[2]);
        start = array.address;
        alignment = std::min(array.alignment, alignment);
        count = word(types.count(type));
    }
    if (!isReachable)
    {
        return;
    }
    const std::uint32_t counter = addVariables(1);
    setVariable(counter, word(0));
    Join end = makeJoin();
    const LoopHeader header = openLoop(loop, {&counter, 1});
    const lil::Value index = variables[counter];
    Join inside = makeJoin();
    Join next = makeJoin();
    loops[loop.index()] = {.atBreak = &end, .atContinue = &next, .deferCount = defers.size()};
    branchTo(builder.compare(lil::IntPredicate::LessU, index, count), inside, end);
    bind(inside);
    const Place from = {
        .address = builder.pointerAdd(start, index, shapeOf(element).size, lil::Flag::Inbounds),
        .alignment = alignment};
    declareLocal(value);
    if (shapeOf(element).isMemory)
    {
        copy(variablePlace(value), from, element, false);
    }
    else
    {
        setLocal(value, loadPlace(from, element));
    }
    if (body.kind(children[1]) != NodeKind::Empty)
    {
        const Local position = body.local(children[1]);
        declareLocal(position);
        setLocal(position, {index});
    }
    lowerScope(children[3]);
    jumpTo(next);
    bind(next);
    if (isReachable)
    {
        setVariable(counter, builder.add(index, word(1), lil::Flag::NoUnsignedWrap));
        repeatLoop(header);
    }
    bind(end);
}

void FunctionLowering::lowerForRange(Node node)
{
    const auto children = body.children(node);
    const Loop loop(body.data(node).number);
    const Local value = body.local(children[0]);
    const Type type = body.data(value).type;
    const lil::Value start = lowerScalar(children[1]);
    const lil::Value last = lowerScalar(children[2]);
    if (!isReachable)
    {
        return;
    }
    const std::uint32_t counter = addVariables(1);
    setVariable(counter, start);
    Join end = makeJoin();
    const LoopHeader header = openLoop(loop, {&counter, 1});
    const lil::Value index = variables[counter];
    Join inside = makeJoin();
    Join next = makeJoin();
    loops[loop.index()] = {.atBreak = &end, .atContinue = &next, .deferCount = defers.size()};
    branchTo(builder.compare(isSigned(type) ? lil::IntPredicate::LessS : lil::IntPredicate::LessU,
                             index, last),
             inside, end);
    bind(inside);
    declareLocal(value);
    setLocal(value, {index});
    lowerScope(children[3]);
    jumpTo(next);
    bind(next);
    if (isReachable)
    {
        const lil::Value one = function.intConstant(function.type(index), 1);
        setVariable(counter, builder.add(index, one,
                                         isSigned(type) ? lil::Flag::NoSignedWrap
                                                        : lil::Flag::NoUnsignedWrap));
        repeatLoop(header);
    }
    bind(end);
}

// Goes to the case that has the value, or to `other`.
void FunctionLowering::lowerSelector(Node node, std::span<Join> cases, Join& other)
{
    constexpr std::uint64_t mostSingleValues = 16;
    const auto children = body.children(node);
    const lil::Value value = lowerScalar(children[0]);
    if (!isReachable)
    {
        return;
    }
    const lil::Type valueType = function.type(value);
    const auto numberOf = [&](Node label) { return *constantInteger(module, body, label); };

    struct Label
    {
        WideInt value;
        std::size_t position;
    };

    std::vector<Label> labels;
    for (std::size_t position = 0; position < cases.size(); ++position)
    {
        const auto parts = body.children(children[position + 1]);
        for (const Node label : parts.first(parts.size() - 1))
        {
            if (body.kind(label) != NodeKind::Range)
            {
                labels.push_back({.value = numberOf(label), .position = position});
                continue;
            }
            WideInt first = numberOf(body.child(label, 0));
            const WideInt last = numberOf(body.child(label, 1));
            const WideInt distance = last - first;
            if (distance.toUnsigned().value_or(mostSingleValues) < mostSingleValues)
            {
                for (; first != last; first += WideInt::one(first.width()))
                {
                    labels.push_back({.value = first, .position = position});
                }
                labels.push_back({.value = last, .position = position});
                continue;
            }
            // One comparison covers a range.
            Join rest = makeJoin();
            const lil::Value moved =
                builder.subtract(value, function.intConstant(valueType, first));
            branchTo(builder.compare(lil::IntPredicate::LessEqualU, moved,
                                     function.intConstant(valueType, distance)),
                     cases[position], rest);
            bind(rest);
        }
    }
    if (labels.empty())
    {
        jumpTo(other);
        return;
    }
    const std::uint32_t exit = addExit(value, labels.size() + 1);
    exits[exit].isSwitch = true;
    addEdge(other, exit, 0);
    for (std::size_t index = 0; index < labels.size(); ++index)
    {
        exits[exit].targets[index + 1].caseValue =
            function.intConstant(valueType, labels[index].value);
        addEdge(cases[labels[index].position], exit, index + 1);
    }
    setUnreachable();
}

void FunctionLowering::lowerSwitch(Node node)
{
    const auto children = body.children(node);
    const std::size_t count = children.size() - 1;
    Join end = makeJoin();
    Join missing = makeJoin();
    std::vector<Join> cases(count, makeJoin());
    std::size_t elsePosition = count;
    for (std::size_t position = 0; position < count; ++position)
    {
        if (body.children(children[position + 1]).size() == 1)
        {
            elsePosition = position;
        }
    }
    lowerSelector(node, cases, elsePosition < count ? cases[elsePosition] : missing);
    Join* const outerCase = nextCase;
    const std::size_t outerDefers = std::exchange(caseDefers, defers.size());
    for (std::size_t position = 0; position < count; ++position)
    {
        bind(cases[position]);
        nextCase = position + 1 < count ? &cases[position + 1] : nullptr;
        lowerScope(body.children(children[position + 1]).back());
        jumpTo(end);
    }
    nextCase = outerCase;
    caseDefers = outerDefers;
    bind(missing);
    if (isReachable)
    {
        // Every named value has a case, but memory from elsewhere can hold any number.
        const TypeKind kind = types.kind(typeOf(children[0]));
        if (kind == TypeKind::Enum || kind == TypeKind::ErrorSet)
        {
            builder.trap(lil::TrapReason::Conversion);
        }
        else
        {
            builder.unreachable();
        }
        setUnreachable();
    }
    bind(end);
}

void FunctionLowering::bindParts(Type variant, std::uint64_t position, const Place& from,
                                 std::span<const Node> parts)
{
    if (parts.empty() || !isReachable)
    {
        return;
    }
    const Type payload = types.variantCases(variant)[position].payload;
    const std::uint64_t offset = (*module.typeLayouts.partOffsets(variant))[1] / 8;
    const Place place = {.address = moveAddress(from.address, offset),
                         .alignment = shapeOf(payload).alignment};
    for (std::size_t index = 0; index < parts.size(); ++index)
    {
        const Local local = body.local(parts[index]);
        const Type type = body.data(local).type;
        const Place part =
            types.kind(payload) == TypeKind::Tuple ? partPlace(place, payload, index) : place;
        declareLocal(local);
        if (shapeOf(type).isMemory)
        {
            copy(variablePlace(local), part, type, false);
        }
        else
        {
            setLocal(local, loadPlace(part, type));
        }
    }
}

void FunctionLowering::lowerReturn(Node node)
{
    const auto children = body.children(node);
    const Shape& shape = shapeOf(resultType);
    Leaves leaves;
    if (children.empty())
    {
        if (types.kind(resultType) == TypeKind::ErrorResult)
        {
            leaves.push(function.intConstant(lil::Type::integer(ErrorCodeBits), 0));
        }
    }
    else if (shape.isMemory)
    {
        lowerInto(children[0], resultPlace);
    }
    else
    {
        leaves = lowerValue(children[0]);
    }
    finishReturn(leaves);
}

void FunctionLowering::finishReturn(const Leaves& leaves)
{
    runDefers(0);
    if (!isReachable)
    {
        return;
    }
    const Shape& shape = shapeOf(resultType);
    switch (interfacePlan.result.mode)
    {
    case PassMode::Leaves:
        builder.ret(std::span<const lil::Value>(leaves.data(), leaves.size()));
        break;
    case PassMode::Pointer:
        if (!shape.isMemory)
        {
            storePlace(resultPlace, resultType, leaves);
        }
        builder.ret();
        break;
    case PassMode::Pieces:
    {
        Place place = resultPlace;
        if (!shape.isMemory)
        {
            place = temporary(resultType, 16);
            storePlace(place, resultType, leaves);
        }
        SmallVector<lil::Value, 8> pieces;
        passPieces(place, interfacePlan.result, pieces);
        builder.ret(std::span<const lil::Value>(pieces.data(), pieces.size()));
        break;
    }
    }
    setUnreachable();
}

void FunctionLowering::returnError(lil::Value code)
{
    const Shape& shape = shapeOf(resultType);
    Leaves leaves;
    if (shape.isMemory)
    {
        builder.store(code, resultPlace.address);
    }
    else
    {
        leaves = poison(resultType);
        leaves[0] = code;
    }
    finishReturn(leaves);
}

} // namespace blitz::hil
