#include "blitz/hil/types.hpp"

namespace blitz::hil
{

Types::Types(Module& owner)
    : i8(owner.types.intType(8, Signedness::Signed)),
      i16(owner.types.intType(16, Signedness::Signed)),
      i32(owner.types.intType(32, Signedness::Signed)),
      i64(owner.types.intType(64, Signedness::Signed)),
      i128(owner.types.intType(128, Signedness::Signed)),
      isize(owner.types.pointerInt(Signedness::Signed)),
      u8(owner.types.intType(8, Signedness::Unsigned)),
      u16(owner.types.intType(16, Signedness::Unsigned)),
      u32(owner.types.intType(32, Signedness::Unsigned)),
      u64(owner.types.intType(64, Signedness::Unsigned)),
      u128(owner.types.intType(128, Signedness::Unsigned)),
      usize(owner.types.pointerInt(Signedness::Unsigned)),
      f16(owner.types.floatType(FloatKind::F16)), f32(owner.types.floatType(FloatKind::F32)),
      f64(owner.types.floatType(FloatKind::F64)), f128(owner.types.floatType(FloatKind::F128)),
      boolean(owner.types.boolType()), nothing(owner.types.voidType()),
      never(owner.types.neverType()), module(owner)
{}

Type Types::signedInt(std::uint32_t bits) const
{
    return module.types.intType(bits, Signedness::Signed);
}

Type Types::unsignedInt(std::uint32_t bits) const
{
    return module.types.intType(bits, Signedness::Unsigned);
}

Type Types::pointer(Type target) const
{
    return module.types.pointer(target);
}

Type Types::constPointer(Type target) const
{
    return module.types.pointer(target, {.isConst = true});
}

Type Types::nullable(Type target) const
{
    return module.types.pointer(target, {.isNullable = true});
}

Type Types::nullableConst(Type target) const
{
    return module.types.pointer(target, {.isConst = true, .isNullable = true});
}

Type Types::slice(Type element) const
{
    return module.types.slice(element);
}

Type Types::constSlice(Type element) const
{
    return module.types.slice(element, true);
}

Type Types::array(std::uint64_t count, Type element) const
{
    return module.types.array(count, element);
}

Type Types::vector(std::uint64_t count, Type element) const
{
    return module.types.vector(count, element);
}

Type Types::tuple(ListView<Type> members) const
{
    return module.types.tuple(members);
}

Type Types::function(Type result, ListView<Type> parameters) const
{
    return module.types.function(result, parameters);
}

Type Types::errorResult(Type errors, Type value) const
{
    return module.types.errorResult(errors, value);
}

Type Types::structure(std::string_view name, ListView<FieldSpec> fields,
                      const RecordOptions& options) const
{
    const Type type = declareStructure(name);
    defineStructure(type, fields, options);
    return type;
}

Type Types::unionOf(std::string_view name, ListView<FieldSpec> fields) const
{
    const Type type = module.types.declareUnion(module.names.intern(name));
    defineStructure(type, fields);
    return type;
}

Type Types::variant(std::string_view name, ListView<CaseSpec> cases) const
{
    const Type type = module.types.declareVariant(module.names.intern(name));
    SmallVector<VariantCase, 8> items;
    for (const CaseSpec& item : cases)
    {
        items.push({.name = module.names.intern(item.name), .payload = item.payload});
    }
    module.types.defineVariant(type, items);
    return type;
}

Type Types::enumeration(std::string_view name, Type integer,
                        ListView<EnumeratorSpec> enumerators) const
{
    const Type type = module.types.declareEnum(module.names.intern(name));
    SmallVector<Enumerator, 16> items;
    for (const EnumeratorSpec& item : enumerators)
    {
        items.push({.name = module.names.intern(item.name),
                    .value = WideInt(64, static_cast<std::uint64_t>(item.value))
                                 .resize(module.types.intBits(integer), Signedness::Signed)});
    }
    module.types.defineEnum(type, integer, {items.data(), items.size()});
    return type;
}

Type Types::errorSet(std::string_view name, ListView<std::string_view> errors) const
{
    const Type type = module.types.declareErrorSet(module.names.intern(name));
    SmallVector<Name, 16> names;
    for (const std::string_view item : errors)
    {
        names.push(module.names.intern(item));
    }
    module.types.defineErrorSet(type, names);
    return type;
}

Type Types::declareStructure(std::string_view name) const
{
    return module.types.declareStruct(module.names.intern(name));
}

void Types::defineStructure(Type type, ListView<FieldSpec> fields,
                            const RecordOptions& options) const
{
    SmallVector<Field, 8> items;
    for (const FieldSpec& item : fields)
    {
        items.push({.name = module.names.intern(item.name),
                    .type = item.type,
                    .alignment = item.alignment});
    }
    module.types.defineRecord(type, items, options);
}

} // namespace blitz::hil
