#include "hil/shapes.hpp"

#include <algorithm>
#include <utility>

namespace blitz::hil
{

lil::Type Shapes::scalar(Type type) const
{
    const TypeTable& types = module.types;
    switch (types.kind(type))
    {
    case TypeKind::Bool:
        return lil::Type::boolean();
    case TypeKind::Int:
        return lil::Type::integer(types.intBits(type));
    case TypeKind::PointerInt:
        return lil::Type::integer(module.layout.pointerBits());
    case TypeKind::Float:
        return lil::Type::floatingPoint(types.floatKind(type));
    case TypeKind::Pointer:
        return lil::Type::pointer(types.pointerOptions(type).addressSpace);
    case TypeKind::Function:
        return lil::Type::pointer();
    case TypeKind::Enum:
        return scalar(types.element(type));
    case TypeKind::ErrorSet:
        return lil::Type::integer(ErrorCodeBits);
    case TypeKind::Vector:
        return lil::Type::vector(scalar(types.element(type)),
                                 static_cast<std::uint32_t>(types.count(type)),
                                 types.isScalable(type));
    default:
        return {};
    }
}

Type partType(const Module& module, Type composite, std::size_t position)
{
    const TypeTable& types = module.types;
    switch (types.kind(composite))
    {
    case TypeKind::Struct:
    case TypeKind::Union:
        return types.fields(composite)[position].type;
    case TypeKind::Tuple:
        return types.members(composite)[position];
    default:
        // The error result: its value.
        return types.element(composite);
    }
}

bool Shapes::addPart(Shape& shape, Type part, std::uint64_t bitOffset)
{
    const Shape& inner = of(part);
    if (inner.isMemory || shape.leaves.size() + inner.leaves.size() > MostLeaves)
    {
        return false;
    }
    for (const Leaf& leaf : inner.leaves)
    {
        shape.leaves.push({.type = leaf.type, .offset = bitOffset / 8 + leaf.offset});
    }
    return true;
}

Shape Shapes::compute(Type type)
{
    const TypeTable& types = module.types;
    const auto layout = module.typeLayouts.layout(type);
    check(layout.has_value(), "the type has no layout");
    Shape shape = {.size = layout->size, .alignment = layout->alignment};
    if (const lil::Type single = scalar(type); single.isValid())
    {
        shape.leaves.push({.type = single});
        return shape;
    }
    const auto offsets = [&] { return *module.typeLayouts.partOffsets(type); };
    bool fits = true;
    switch (types.kind(type))
    {
    case TypeKind::Void:
    case TypeKind::Never:
        break;
    case TypeKind::Slice:
        shape.leaves.push({.type = lil::Type::pointer()});
        shape.leaves.push(
            {.type = lil::Type::integer(module.layout.pointerBits()), .offset = offsets()[1] / 8});
        break;
    case TypeKind::ErrorResult:
        shape.leaves.push({.type = lil::Type::integer(ErrorCodeBits)});
        fits = addPart(shape, types.element(type), offsets()[1]);
        break;
    case TypeKind::Tuple:
        for (std::size_t index = 0; index < types.members(type).size() && fits; ++index)
        {
            fits = addPart(shape, types.members(type)[index], offsets()[index]);
        }
        break;
    case TypeKind::Struct:
        fits = types.recordOptions(type).order != FieldOrder::Packed;
        for (std::size_t index = 0; index < types.fields(type).size() && fits; ++index)
        {
            fits = addPart(shape, types.fields(type)[index].type, offsets()[index]);
        }
        break;
    default:
        fits = false;
        break;
    }
    if (!fits)
    {
        shape.isMemory = true;
        shape.leaves.clear();
    }
    return shape;
}

const Shape& Shapes::of(Type type)
{
    if (const std::size_t* found = known.find(type))
    {
        return *shapes[*found];
    }
    auto shape = std::make_unique<Shape>(compute(type));
    known.insert(type, shapes.size());
    shapes.push_back(std::move(shape));
    return *shapes.back();
}

std::size_t Shapes::firstLeaf(Type composite, std::size_t member)
{
    const TypeKind kind = module.types.kind(composite);
    if (kind == TypeKind::Slice || kind == TypeKind::ErrorResult)
    {
        // The error code comes first.
        return member;
    }
    std::size_t result = 0;
    for (std::size_t index = 0; index < member; ++index)
    {
        result += of(partType(module, composite, index)).leaves.size();
    }
    return result;
}

} // namespace blitz::hil
