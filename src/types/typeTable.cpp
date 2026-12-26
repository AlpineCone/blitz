#include "blitz/types/typeTable.hpp"

#include "types/names.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>

namespace blitz
{
namespace
{

std::string_view conventionName(CallingConvention convention)
{
    switch (convention)
    {
    case CallingConvention::Blitz:
        return "blitz";
    case CallingConvention::C:
        return "C";
    case CallingConvention::SysV64:
        return "sysv64";
    case CallingConvention::Win64:
        return "win64";
    }
    return "unknown";
}

bool isValidAlignment(std::uint32_t alignment)
{
    return alignment == 0 || std::has_single_bit(alignment);
}

} // namespace

bool TypeTable::Info::operator==(const Info& other) const
{
    return kind == other.kind && detail == other.detail && isConst == other.isConst &&
           isNullable == other.isNullable && isScalable == other.isScalable &&
           isVariadic == other.isVariadic && alignmentOrBits == other.alignmentOrBits &&
           element == other.element && errors == other.errors && count == other.count &&
           std::ranges::equal(members, other.members);
}

std::uint64_t TypeTable::hashInfo(const Info& info)
{
    const std::uint64_t flags =
        std::uint64_t{info.isConst} | std::uint64_t{info.isNullable} << 1 |
        std::uint64_t{info.isScalable} << 2 | std::uint64_t{info.isVariadic} << 3 |
        std::uint64_t{info.detail} << 8 | static_cast<std::uint64_t>(info.kind) << 16 |
        std::uint64_t{info.alignmentOrBits} << 32;
    std::uint64_t hash = combineHash(hashValue(info.element), flags);
    hash = combineHash(hash, hashValue(info.errors));
    hash = combineHash(hash, info.count);
    return combineHash(hash, hashRange(info.members));
}

TypeTable::TypeTable(StringInterner& nameTable, Allocator& memory)
    : names(&nameTable), storage(memory), types(memory), namedTypes(memory), index(memory)
{
    voidHandle = intern({.kind = TypeKind::Void});
    neverHandle = intern({.kind = TypeKind::Never});
    boolHandle = intern({.kind = TypeKind::Bool});
}

Type TypeTable::intern(Info info)
{
    const std::uint64_t hash = hashInfo(info);
    const std::uint32_t existing =
        index.find(hash, [&](std::uint32_t position) { return types[position] == info; });
    if (existing != HashIndex::notFound)
    {
        return Type{existing};
    }
    info.members = storage.copyArray(info.members);
    const Type type{types.size()};
    types.push(info);
    index.insert(hash, type.index(),
                 [&](std::uint32_t position) { return hashInfo(types[position]); });
    return type;
}

Type TypeTable::intType(std::uint32_t bits, Signedness signedness)
{
    check(bits >= 1 && bits <= MaxIntBits, "integer width out of range");
    return intern({.kind = TypeKind::Int,
                   .detail = static_cast<std::uint8_t>(signedness),
                   .alignmentOrBits = bits});
}

Type TypeTable::pointerInt(Signedness signedness)
{
    return intern({.kind = TypeKind::PointerInt, .detail = static_cast<std::uint8_t>(signedness)});
}

Type TypeTable::floatType(FloatKind kind)
{
    return intern({.kind = TypeKind::Float, .detail = static_cast<std::uint8_t>(kind)});
}

Type TypeTable::pointer(Type target, const PointerOptions& options)
{
    check(isValidAlignment(options.alignment), "alignment must be a power of two");
    return intern({.kind = TypeKind::Pointer,
                   .detail = options.addressSpace,
                   .isConst = options.isConst,
                   .isNullable = options.isNullable,
                   .alignmentOrBits = options.alignment,
                   .element = target});
}

Type TypeTable::slice(Type element, bool isConst)
{
    return intern({.kind = TypeKind::Slice, .isConst = isConst, .element = element});
}

Type TypeTable::array(std::uint64_t count, Type element)
{
    return intern({.kind = TypeKind::Array, .element = element, .count = count});
}

Type TypeTable::vector(std::uint64_t count, Type element, bool isScalable)
{
    check(count > 0, "a vector needs at least one element");
    check(isInteger(element) || kind(element) == TypeKind::Float ||
              kind(element) == TypeKind::Bool || kind(element) == TypeKind::Pointer,
          "a vector element must be a number, bool or pointer");
    return intern(
        {.kind = TypeKind::Vector, .isScalable = isScalable, .element = element, .count = count});
}

Type TypeTable::tuple(std::span<const Type> members)
{
    return intern({.kind = TypeKind::Tuple, .members = members});
}

Type TypeTable::function(Type result, std::span<const Type> parameters,
                         CallingConvention convention, bool isVariadic)
{
    return intern({.kind = TypeKind::Function,
                   .detail = static_cast<std::uint8_t>(convention),
                   .isVariadic = isVariadic,
                   .element = result,
                   .members = parameters});
}

Type TypeTable::rawBytes(std::uint64_t size)
{
    return intern({.kind = TypeKind::RawBytes, .count = size});
}

Type TypeTable::errorResult(Type errors, Type value)
{
    check(kind(errors) == TypeKind::ErrorSet, "the error part of a result must be an error set");
    return intern({.kind = TypeKind::ErrorResult, .element = value, .errors = errors});
}

Type TypeTable::declare(TypeKind kind, Name name)
{
    const Type type = intern({.kind = kind, .count = namedTypes.size()});
    namedTypes.push(NamedType{.name = name});
    return type;
}

const TypeTable::NamedType& TypeTable::named(Type type) const
{
    check(isNamed(type), "this type has no name");
    return namedTypes[info(type).count];
}

TypeTable::NamedType& TypeTable::define(Type type)
{
    check(isNamed(type), "only named types can be defined");
    NamedType& target = namedTypes[info(type).count];
    check(!target.isDefined, "the type is already defined");
    target.isDefined = true;
    return target;
}

void TypeTable::defineRecord(Type type, std::span<const Field> fields, const RecordOptions& options)
{
    check(kind(type) == TypeKind::Struct || kind(type) == TypeKind::Union,
          "only structs and unions have fields");
    check(isValidAlignment(options.alignment), "alignment must be a power of two");
    check(std::ranges::all_of(fields, isValidAlignment, &Field::alignment),
          "alignment must be a power of two");
    NamedType& target = define(type);
    target.fields = storage.copyArray(fields);
    target.options = options;
}

void TypeTable::defineEnum(Type type, Type backing, std::span<const Enumerator> enumerators)
{
    check(kind(type) == TypeKind::Enum, "this type is not an enum");
    check(isInteger(backing), "an enum must be stored as an integer");
    NamedType& target = define(type);
    target.enumerators.assign(enumerators.begin(), enumerators.end());
    target.backing = backing;
}

void TypeTable::defineVariant(Type type, std::span<const VariantCase> cases)
{
    check(kind(type) == TypeKind::Variant, "this type is not a variant");
    check(!cases.empty(), "a variant needs at least one case");
    define(type).cases = storage.copyArray(cases);
}

void TypeTable::defineErrorSet(Type type, std::span<const Name> errors)
{
    check(kind(type) == TypeKind::ErrorSet, "this type is not an error set");
    define(type).errors = storage.copyArray(errors);
}

Type TypeTable::element(Type type) const
{
    return kind(type) == TypeKind::Enum ? named(type).backing : info(type).element;
}

Signedness TypeTable::signedness(Type type) const
{
    check(isInteger(type), "only integers have a sign");
    return static_cast<Signedness>(info(type).detail);
}

FloatKind TypeTable::floatKind(Type type) const
{
    check(kind(type) == TypeKind::Float, "this type is not a float");
    return static_cast<FloatKind>(info(type).detail);
}

PointerOptions TypeTable::pointerOptions(Type type) const
{
    const Info& pointer = info(type);
    check(pointer.kind == TypeKind::Pointer, "this type is not a pointer");
    return {.isConst = pointer.isConst,
            .isNullable = pointer.isNullable,
            .alignment = pointer.alignmentOrBits,
            .addressSpace = pointer.detail};
}

CallingConvention TypeTable::callingConvention(Type type) const
{
    check(kind(type) == TypeKind::Function, "this type is not a function");
    return static_cast<CallingConvention>(info(type).detail);
}

bool TypeTable::isInteger(Type type) const
{
    return kind(type) == TypeKind::Int || kind(type) == TypeKind::PointerInt;
}

std::string TypeTable::toString(Type type) const
{
    std::string text;
    append(text, type);
    return text;
}

void TypeTable::appendList(std::string& text, std::span<const Type> list) const
{
    for (std::size_t position = 0; position < list.size(); ++position)
    {
        text += position == 0 ? "" : ", ";
        append(text, list[position]);
    }
}

void TypeTable::append(std::string& text, Type type) const
{
    const Info& data = info(type);
    switch (data.kind)
    {
    case TypeKind::Void:
        text += "void";
        return;
    case TypeKind::Never:
        text += "never";
        return;
    case TypeKind::Bool:
        text += "bool";
        return;
    case TypeKind::Int:
        text += signedness(type) == Signedness::Signed ? 'i' : 'u';
        text += std::to_string(data.alignmentOrBits);
        return;
    case TypeKind::PointerInt:
        text += signedness(type) == Signedness::Signed ? "isize" : "usize";
        return;
    case TypeKind::Float:
        text += floatFormat(floatKind(type)).name;
        return;
    case TypeKind::Pointer:
        text += data.isNullable ? "?*" : "*";
        if (data.detail != 0)
        {
            text += std::format("space({}) ", data.detail);
        }
        if (data.alignmentOrBits != 0)
        {
            text += std::format("align({}) ", data.alignmentOrBits);
        }
        text += data.isConst ? "const " : "";
        append(text, data.element);
        return;
    case TypeKind::Slice:
        text += data.isConst ? "[]const " : "[]";
        append(text, data.element);
        return;
    case TypeKind::Array:
        text += std::format("[{}]", data.count);
        append(text, data.element);
        return;
    case TypeKind::Vector:
        text += std::format("<{}{}>", data.count, data.isScalable ? "n" : "");
        append(text, data.element);
        return;
    case TypeKind::Tuple:
        text += '(';
        appendList(text, data.members);
        text += ')';
        return;
    case TypeKind::Function:
    {
        const CallingConvention convention = callingConvention(type);
        if (convention != CallingConvention::Blitz)
        {
            text += std::format("extern \"{}\" ", conventionName(convention));
        }
        text += "fn(";
        appendList(text, data.members);
        if (data.isVariadic)
        {
            text += data.members.empty() ? "..." : ", ...";
        }
        text += ") ";
        append(text, data.element);
        return;
    }
    case TypeKind::RawBytes:
        text += std::format("raw[{}]", data.count);
        return;
    case TypeKind::ErrorResult:
        append(text, data.errors);
        text += '!';
        append(text, data.element);
        return;
    case TypeKind::Struct:
    case TypeKind::Union:
    case TypeKind::Enum:
    case TypeKind::Variant:
    case TypeKind::ErrorSet:
        text += quoteName(names->text(name(type)));
        return;
    }
}

} // namespace blitz
