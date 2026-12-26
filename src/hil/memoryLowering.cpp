#include "hil/functionLowering.hpp"
#include "hil/matchLowering.hpp"

#include <algorithm>
#include <bit>
#include <numeric>
#include <utility>

// Places, and values that live in memory.
namespace blitz::hil
{

bool FunctionLowering::hasPlace(Node node) const
{
    switch (body.kind(node))
    {
    case NodeKind::Variable:
    case NodeKind::Global:
    case NodeKind::Deref:
        return true;
    case NodeKind::Member:
        return hasPlace(body.child(node, 0));
    case NodeKind::Element:
    {
        const TypeKind base = types.kind(typeOf(body.child(node, 0)));
        return base == TypeKind::Slice || base == TypeKind::Pointer ||
               hasPlace(body.child(node, 0));
    }
    case NodeKind::Rule:
        return body.data(node).detailAs<RuleKind>() == RuleKind::Unchecked &&
               hasPlace(body.child(node, 0));
    default:
        return false;
    }
}

lil::Value FunctionLowering::moveAddress(lil::Value address, std::uint64_t offset)
{
    return offset == 0 ? address
                       : builder.pointerAdd(address, word(offset), 1, lil::Flag::Inbounds);
}

Place FunctionLowering::temporary(Type type, std::uint64_t smallestSize)
{
    const Shape& shape = shapeOf(type);
    const std::uint64_t alignment =
        smallestSize != 0 ? std::max<std::uint64_t>(shape.alignment, 8) : shape.alignment;
    return {.address = function.addSlot(std::max(shape.size, smallestSize), alignment),
            .alignment = alignment};
}

Place FunctionLowering::variablePlace(Local local)
{
    const LocalState& state = locals[local.index()];
    return isInMemory(local)
               ? state.slot
               : Place{.kind = Place::Kind::Variables, .firstVariable = state.firstVariable};
}

Place FunctionLowering::partPlace(const Place& base, Type composite, std::size_t position)
{
    Place part = base;
    if (base.kind == Place::Kind::Variables)
    {
        part.firstVariable +=
            static_cast<std::uint32_t>(owner.shapes.firstLeaf(composite, position));
        return part;
    }
    const std::uint64_t bits = (*module.typeLayouts.partOffsets(composite))[position];
    const TypeKind kind = types.kind(composite);
    const bool isPacked = (kind == TypeKind::Struct || kind == TypeKind::Union) &&
                          types.recordOptions(composite).order == FieldOrder::Packed;
    if (!isPacked && base.kind == Place::Kind::Memory)
    {
        part.address = moveAddress(base.address, bits / 8);
        part.alignment = std::gcd(base.alignment, bits / 8);
        return part;
    }
    const Type type = partType(module, composite, position);
    const std::uint64_t start = base.bit + bits;
    const bool isWhole =
        start % 8 == 0 && *module.typeLayouts.packedBits(type) == shapeOf(type).size * 8;
    part.address = moveAddress(base.address, start / 8);
    part.alignment = start / 8 == 0 ? base.alignment : std::gcd(base.alignment, start / 8);
    part.kind = isWhole ? Place::Kind::Memory : Place::Kind::Bits;
    part.bit = static_cast<std::uint32_t>(start % 8);
    return part;
}

Place FunctionLowering::elementPlace(Node node)
{
    const Node base = body.child(node, 0);
    const Node index = body.child(node, 1);
    const Type type = typeOf(base);
    const Shape& element = shapeOf(typeOf(node));
    const auto step = [&](lil::Value address, std::uint64_t alignment, lil::Value count) -> Place
    {
        const lil::Value position = lowerIndex(index, count);
        const auto known = function.constantWord(position);
        return {.address = known ? moveAddress(address, *known * element.size)
                                 : builder.pointerAdd(address, position, element.size),
                .alignment = std::gcd(alignment, element.size)};
    };
    switch (types.kind(type))
    {
    case TypeKind::Slice:
    {
        const Leaves slice = lowerValue(base);
        return step(slice[0], element.alignment, slice[1]);
    }
    case TypeKind::Pointer:
    {
        const std::uint32_t alignment = types.pointerOptions(type).alignment;
        return step(lowerScalar(base), alignment != 0 ? alignment : element.alignment, {});
    }
    case TypeKind::Vector:
    {
        Place place = lowerPlace(base);
        place.vectorType = owner.shapes.scalar(type);
        place.lane = lowerIndex(index, word(types.count(type)));
        return place;
    }
    default:
    {
        const Place place = lowerToMemory(base);
        if (place.kind == Place::Kind::Bits)
        {
            owner.unsupported(body.location(node), "arrays that do not start at a full byte");
        }
        return step(place.address, place.alignment, word(types.count(type)));
    }
    }
}

Place FunctionLowering::lowerPlace(Node node)
{
    const NodeData& item = body.data(node);
    if (!isReachable)
    {
        // Nothing is read or written here.
        return {.address = function.poison(lil::Type::pointer())};
    }
    switch (item.kind)
    {
    case NodeKind::Variable:
        return variablePlace(Local(item.number));
    case NodeKind::Global:
    {
        const lil::Symbol symbol = owner.symbolOf(Symbol(item.number));
        const bool isThreadLocal = owner.result->global(symbol)->isThreadLocal;
        return {.address =
                    isThreadLocal ? builder.threadLocalAddress(symbol) : function.address(symbol),
                .alignment = shapeOf(item.type).alignment};
    }
    case NodeKind::Deref:
    {
        const Node pointer = body.child(node, 0);
        const std::uint32_t alignment = types.pointerOptions(typeOf(pointer)).alignment;
        return {.address = lowerScalar(pointer),
                .alignment = alignment != 0 ? alignment : shapeOf(item.type).alignment};
    }
    case NodeKind::Member:
    {
        const Node base = body.child(node, 0);
        const Place place = hasPlace(base) ? lowerPlace(base) : lowerToMemory(base);
        return partPlace(place, typeOf(base), item.number);
    }
    case NodeKind::Element:
        return elementPlace(node);
    case NodeKind::Rule:
    {
        const bool outer = std::exchange(rules.dropsBounds, true);
        const Place place = lowerPlace(body.child(node, 0));
        rules.dropsBounds = outer;
        return place;
    }
    default:
        std::unreachable();
    }
}

Place FunctionLowering::lowerToMemory(Node node)
{
    if (hasPlace(node))
    {
        const Place place = lowerPlace(node);
        if (place.kind != Place::Kind::Variables)
        {
            return place;
        }
    }
    const Place place = temporary(typeOf(node));
    lowerInto(node, place);
    return place;
}

Leaves FunctionLowering::loadPlace(const Place& place, Type type)
{
    const Shape& shape = shapeOf(type);
    if (!isReachable)
    {
        return poison(type);
    }
    Leaves leaves;
    if (place.lane.isValid())
    {
        const lil::Value vector =
            place.kind == Place::Kind::Variables
                ? variables[place.firstVariable]
                : builder.load(place.vectorType, place.address, place.alignment);
        return {builder.extract(vector, place.lane)};
    }
    for (std::size_t index = 0; index < shape.leaves.size(); ++index)
    {
        const Leaf& leaf = shape.leaves[index];
        switch (place.kind)
        {
        case Place::Kind::Variables:
        {
            const lil::Value value = variables[place.firstVariable + index];
            leaves.push(value.isValid() ? value : function.poison(leaf.type));
            break;
        }
        case Place::Kind::Memory:
            leaves.push(builder.load(leaf.type, moveAddress(place.address, leaf.offset),
                                     std::gcd(place.alignment, leaf.offset)));
            break;
        case Place::Kind::Bits:
        {
            Place part = place;
            part.address = moveAddress(place.address, leaf.offset);
            leaves.push(loadBits(part, leaf.type));
            break;
        }
        }
    }
    return leaves;
}

void FunctionLowering::storePlace(const Place& place, Type type, const Leaves& leaves)
{
    const Shape& shape = shapeOf(type);
    if (!isReachable)
    {
        return;
    }
    if (place.lane.isValid())
    {
        const bool isVariable = place.kind == Place::Kind::Variables;
        const lil::Value old = isVariable
                                   ? variables[place.firstVariable]
                                   : builder.load(place.vectorType, place.address, place.alignment);
        const lil::Value changed = builder.insert(old, leaves[0], place.lane);
        if (isVariable)
        {
            setVariable(place.firstVariable, changed);
        }
        else
        {
            builder.store(changed, place.address, place.alignment);
        }
        return;
    }
    for (std::size_t index = 0; index < shape.leaves.size(); ++index)
    {
        const Leaf& leaf = shape.leaves[index];
        switch (place.kind)
        {
        case Place::Kind::Variables:
            setVariable(static_cast<std::uint32_t>(place.firstVariable + index), leaves[index]);
            break;
        case Place::Kind::Memory:
            builder.store(leaves[index], moveAddress(place.address, leaf.offset),
                          std::gcd(place.alignment, leaf.offset));
            break;
        case Place::Kind::Bits:
        {
            Place part = place;
            part.address = moveAddress(place.address, leaf.offset);
            storeBits(part, leaf.type, leaves[index]);
            break;
        }
        }
    }
}

namespace
{

struct Chunk
{
    std::uint32_t offset; // In bytes.
    std::uint32_t bits;
};

// Splits bytes into accesses that every processor has.
SmallVector<Chunk, 4> chunksOf(std::uint32_t byteCount)
{
    SmallVector<Chunk, 4> chunks;
    for (std::uint32_t offset = 0; offset < byteCount;)
    {
        const std::uint32_t size = std::min(std::bit_floor(byteCount - offset), 8U);
        chunks.push({.offset = offset, .bits = size * 8});
        offset += size;
    }
    return chunks;
}

} // namespace

// Reads the bytes around the bits, and moves the bits into place.
lil::Value FunctionLowering::loadBits(const Place& place, lil::Type type)
{
    const std::uint32_t bits = type.elementBits(function.pointerBits());
    const std::uint32_t byteCount = (place.bit + bits + 7) / 8;
    const lil::Type whole = lil::Type::integer(std::max(std::bit_ceil(byteCount) * 8, 8U));
    lil::Value value;
    for (const Chunk& chunk : chunksOf(byteCount))
    {
        const lil::Type part = lil::Type::integer(chunk.bits);
        lil::Value loaded =
            builder.load(part, moveAddress(place.address, chunk.offset), 1, lil::Flag::Frozen);
        if (part != whole)
        {
            loaded = builder.convert(lil::Opcode::ZExt, whole, loaded);
        }
        if (chunk.offset != 0)
        {
            loaded = builder.binary(lil::Opcode::Shl, loaded,
                                    function.intConstant(whole, std::int64_t{chunk.offset} * 8));
        }
        value = value.isValid() ? builder.bitOr(value, loaded) : loaded;
    }
    if (place.bit != 0)
    {
        value = builder.binary(lil::Opcode::ShrU, value, function.intConstant(whole, place.bit));
    }
    const lil::Type exact = lil::Type::integer(bits);
    if (exact != whole)
    {
        value = builder.convert(lil::Opcode::Trunc, exact, value);
    }
    if (type.holdsPointers())
    {
        return builder.convert(lil::Opcode::PtrFromInt, type, value);
    }
    return type == exact ? value : builder.convert(lil::Opcode::Bitcast, type, value);
}

void FunctionLowering::storeBits(const Place& place, lil::Type type, lil::Value value)
{
    const std::uint32_t bits = type.elementBits(function.pointerBits());
    const std::uint32_t byteCount = (place.bit + bits + 7) / 8;
    const lil::Type exact = lil::Type::integer(bits);
    const lil::Type whole = lil::Type::integer(std::max(std::bit_ceil(byteCount) * 8, 8U));
    if (type.holdsPointers())
    {
        value = builder.convert(lil::Opcode::PtrExpose, exact, value);
    }
    else if (type != exact)
    {
        value = builder.convert(lil::Opcode::Bitcast, exact, value);
    }
    if (exact != whole)
    {
        value = builder.convert(lil::Opcode::ZExt, whole, value);
    }
    if (place.bit != 0)
    {
        value = builder.binary(lil::Opcode::Shl, value, function.intConstant(whole, place.bit));
    }
    const WideInt mask =
        WideInt::allOnes(bits).resize(whole.intWidth(), Signedness::Unsigned).shiftLeft(place.bit);
    for (const Chunk& chunk : chunksOf(byteCount))
    {
        const lil::Type part = lil::Type::integer(chunk.bits);
        const lil::Value address = moveAddress(place.address, chunk.offset);
        lil::Value piece = value;
        if (chunk.offset != 0)
        {
            piece = builder.binary(lil::Opcode::ShrU, piece,
                                   function.intConstant(whole, std::int64_t{chunk.offset} * 8));
        }
        if (part != whole)
        {
            piece = builder.convert(lil::Opcode::Trunc, part, piece);
        }
        const WideInt kept = ~mask.shiftRight(chunk.offset * 8, Signedness::Unsigned)
                                  .resize(chunk.bits, Signedness::Unsigned);
        if (!kept.isZero())
        {
            const lil::Value old = builder.load(part, address, 1, lil::Flag::Frozen);
            piece = builder.bitOr(piece, builder.bitAnd(old, function.intConstant(part, kept)));
        }
        builder.store(piece, address, 1);
    }
}

void FunctionLowering::copy(const Place& to, const Place& from, Type type, bool mayOverlap)
{
    const Shape& shape = shapeOf(type);
    if (!isReachable || shape.size == 0)
    {
        return;
    }
    if (to.kind == Place::Kind::Bits || from.kind == Place::Kind::Bits)
    {
        owner.unsupported({}, "large values that do not start at a full byte");
        return;
    }
    builder.memory(mayOverlap ? lil::Opcode::MemMove : lil::Opcode::MemCopy, to.address,
                   from.address, word(shape.size), std::min(to.alignment, from.alignment));
}

void FunctionLowering::clear(const Place& to, Type type)
{
    const std::uint64_t size = shapeOf(type).size;
    if (isReachable && size != 0)
    {
        builder.memory(lil::Opcode::MemFill, to.address,
                       function.intConstant(lil::Type::integer(8), 0), word(size), to.alignment);
    }
}

void FunctionLowering::lowerInto(Node node, const Place& place)
{
    const NodeData& item = body.data(node);
    if (!shapeOf(item.type).isMemory)
    {
        storePlace(place, item.type, lowerValue(node));
        return;
    }
    if (!isReachable)
    {
        return;
    }
    if (hasPlace(node))
    {
        copy(place, lowerPlace(node), item.type, false);
        return;
    }
    const auto children = body.children(node);
    builder.setLocation(item.location);
    switch (item.kind)
    {
    case NodeKind::Zero:
        clear(place, item.type);
        break;
    case NodeKind::Uninit:
        break;
    case NodeKind::Make:
        lowerMake(node, place);
        break;
    case NodeKind::MakeCase:
    {
        const lil::Type tag = lil::Type::integer(module.typeLayouts.variantTagBits(item.type));
        const Type payload = types.variantCases(item.type)[item.number].payload;
        if (!children.empty())
        {
            const std::uint64_t offset = (*module.typeLayouts.partOffsets(item.type))[1] / 8;
            lowerInto(children[0], {.address = moveAddress(place.address, offset),
                                    .alignment = shapeOf(payload).alignment});
        }
        if (isReachable)
        {
            builder.store(function.intConstant(tag, static_cast<std::int64_t>(item.number)),
                          place.address);
        }
        break;
    }
    case NodeKind::Call:
        lowerCall(node, &place);
        break;
    case NodeKind::Select:
    case NodeKind::Match:
        lowerChoices(node, [&](Node choice) { lowerInto(choice, place); });
        break;
    case NodeKind::Rule:
    {
        const Rules outer = rules;
        const auto kind = item.detailAs<RuleKind>();
        rules.dropsBounds |= kind == RuleKind::Unchecked;
        rules.arithmetic = kind == RuleKind::Unchecked ? rules.arithmetic : kind;
        lowerInto(children[0], place);
        rules = outer;
        break;
    }
    case NodeKind::Convert:
    {
        const Place code = partPlace(place, item.type, 0);
        switch (item.detailAs<Conversion>())
        {
        case Conversion::ErrorToResult:
        {
            const lil::Value error = lowerScalar(children[0]);
            if (isReachable)
            {
                builder.store(error, code.address);
            }
            break;
        }
        case Conversion::ValueToResult:
            lowerInto(children[0], partPlace(place, item.type, 1));
            if (isReachable)
            {
                builder.store(function.intConstant(lil::Type::integer(ErrorCodeBits), 0),
                              code.address);
            }
            break;
        default:
            // From `never`: the operand does not end.
            lowerStatement(children[0]);
            break;
        }
        break;
    }
    case NodeKind::Try:
    {
        Leaves unused;
        Place memory;
        const lil::Value code = lowerErrorCode(children[0], unused, memory);
        if (!isReachable)
        {
            break;
        }
        Join good = makeJoin();
        Join bad = makeJoin();
        branchTo(builder.compare(lil::IntPredicate::Equal, code,
                                 function.intConstant(function.type(code), 0)),
                 good, bad);
        bind(bad);
        const Rules outer = std::exchange(rules, {});
        returnError(code);
        rules = outer;
        bind(good);
        copy(place, partPlace(memory, typeOf(children[0]), 1), item.type, false);
        break;
    }
    case NodeKind::Catch:
    {
        Leaves unused;
        Place memory;
        const lil::Value code = lowerErrorCode(children[0], unused, memory);
        if (!isReachable)
        {
            break;
        }
        Join good = makeJoin();
        Join bad = makeJoin();
        Join end = makeJoin();
        branchTo(builder.compare(lil::IntPredicate::Equal, code,
                                 function.intConstant(function.type(code), 0)),
                 good, bad);
        bind(good);
        copy(place, partPlace(memory, typeOf(children[0]), 1), item.type, false);
        jumpTo(end);
        bind(bad);
        if (children.size() == 3)
        {
            const Local local = body.local(children[2]);
            declareLocal(local);
            setLocal(local, {code});
        }
        lowerInto(children[1], place);
        jumpTo(end);
        bind(end);
        break;
    }
    default:
        std::unreachable();
    }
}

void FunctionLowering::lowerMake(Node node, const Place& place)
{
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    switch (types.kind(item.type))
    {
    case TypeKind::Array:
    {
        const std::uint64_t stride = shapeOf(types.element(item.type)).size;
        for (std::size_t index = 0; index < children.size(); ++index)
        {
            const std::uint64_t offset = index * stride;
            lowerInto(children[index], {.address = moveAddress(place.address, offset),
                                        .alignment = std::gcd(place.alignment, offset)});
        }
        break;
    }
    case TypeKind::Union:
        lowerInto(children[0], partPlace(place, item.type, item.number));
        break;
    default:
        if (types.kind(item.type) == TypeKind::Struct &&
            types.recordOptions(item.type).order == FieldOrder::Packed)
        {
            // Fields share bytes, so all of them need a value first.
            clear(place, item.type);
        }
        for (std::size_t index = 0; index < children.size(); ++index)
        {
            lowerInto(children[index], partPlace(place, item.type, index));
        }
        break;
    }
}

} // namespace blitz::hil
