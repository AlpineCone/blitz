#pragma once

#include "blitz/base/arena.hpp"
#include "blitz/base/floatValue.hpp"
#include "blitz/base/handle.hpp"
#include "blitz/base/hashMap.hpp"
#include "blitz/base/stringInterner.hpp"
#include "blitz/base/wideInt.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace blitz
{

// A HIL type. Two types are the same exactly when their handles are equal.
using Type = Handle<struct TypeTag>;

enum class TypeKind : std::uint8_t
{
    Void,
    Never,
    Bool,
    Int,         // u8, i32, u5
    PointerInt,  // usize, isize
    Float,       // f32
    Pointer,     // *T
    Slice,       // []T
    Array,       // [16]T
    Vector,      // <4>T
    Tuple,       // (T, U)
    Function,    // fn(T, U) R
    RawBytes,    // raw[16]
    ErrorResult, // E!T
    // Types with a name. Each declaration makes a new type.
    Struct,
    Union,
    Enum,
    Variant,
    ErrorSet,
};

enum class CallingConvention : std::uint8_t
{
    Blitz, // Chosen freely by Blitz. The default for functions that are not visible outside.
    C,     // The C convention of the target.
    SysV64,
    Win64,
};

struct PointerOptions
{
    bool isConst = false;
    bool isNullable = false;
    std::uint32_t alignment = 0; // Zero means the natural alignment of the target type.
    std::uint8_t addressSpace = 0;

    friend bool operator==(const PointerOptions&, const PointerOptions&) = default;
};

struct Field
{
    Name name;
    Type type;
    std::uint32_t alignment = 0; // Zero means the natural alignment.
};

struct Enumerator
{
    Name name;
    WideInt value;
};

// One choice of a variant. The payload may be void.
struct VariantCase
{
    Name name;
    Type payload;
};

enum class FieldOrder : std::uint8_t
{
    AsWritten, // The C layout.
    Smallest,  // Sorted to remove padding.
    Packed,    // No padding at all: a `u5` takes five bits.
};

struct RecordOptions
{
    FieldOrder order = FieldOrder::AsWritten;
    std::uint32_t alignment = 0; // Raises the alignment of the whole type. Zero has no effect.
};

// Creates and stores all types of a program. Equal types are stored once. Building types is not
// thread-safe, but any number of threads can read a table that no longer changes.
class TypeTable
{
public:
    explicit TypeTable(StringInterner& names, Allocator& memory = systemAllocator());
    TypeTable(const TypeTable&) = delete;
    TypeTable& operator=(const TypeTable&) = delete;

    [[nodiscard]] Type voidType() const { return voidHandle; }

    [[nodiscard]] Type neverType() const { return neverHandle; }

    [[nodiscard]] Type boolType() const { return boolHandle; }

    Type intType(std::uint32_t bits, Signedness signedness);
    Type pointerInt(Signedness signedness);
    Type floatType(FloatKind kind);
    Type pointer(Type target, const PointerOptions& options = {});
    Type slice(Type element, bool isConst = false);
    Type array(std::uint64_t count, Type element);
    // A scalable vector has a multiple of `count` elements that the processor decides.
    Type vector(std::uint64_t count, Type element, bool isScalable = false);
    Type tuple(std::span<const Type> members);
    Type function(Type result, std::span<const Type> parameters,
                  CallingConvention convention = CallingConvention::Blitz, bool isVariadic = false);
    Type rawBytes(std::uint64_t size);
    Type errorResult(Type errors, Type value);

    // Declares a named type. Its contents can be defined later, so types can refer to each other.
    Type declareStruct(Name name) { return declare(TypeKind::Struct, name); }

    Type declareUnion(Name name) { return declare(TypeKind::Union, name); }

    Type declareEnum(Name name) { return declare(TypeKind::Enum, name); }

    Type declareVariant(Name name) { return declare(TypeKind::Variant, name); }

    Type declareErrorSet(Name name) { return declare(TypeKind::ErrorSet, name); }

    // Each named type can be defined once.
    void defineRecord(Type type, std::span<const Field> fields, const RecordOptions& options = {});
    void defineEnum(Type type, Type backing, std::span<const Enumerator> enumerators);
    void defineVariant(Type type, std::span<const VariantCase> cases);
    void defineErrorSet(Type type, std::span<const Name> errors);

    [[nodiscard]] TypeKind kind(Type type) const { return info(type).kind; }

    // The target of a pointer, the element of a slice, array or vector, the result of a function,
    // the value of an error result, or the integer behind an enum.
    [[nodiscard]] Type element(Type type) const;

    // The members of a tuple or the parameters of a function.
    [[nodiscard]] std::span<const Type> members(Type type) const { return info(type).members; }

    // The elements of an array or vector, or the bytes of a raw type.
    [[nodiscard]] std::uint64_t count(Type type) const { return info(type).count; }

    [[nodiscard]] std::uint32_t intBits(Type type) const { return info(type).alignmentOrBits; }

    [[nodiscard]] Signedness signedness(Type type) const;
    [[nodiscard]] FloatKind floatKind(Type type) const;
    [[nodiscard]] PointerOptions pointerOptions(Type type) const;

    [[nodiscard]] bool isConstSlice(Type type) const { return info(type).isConst; }

    [[nodiscard]] bool isScalable(Type type) const { return info(type).isScalable; }

    [[nodiscard]] bool isVariadic(Type type) const { return info(type).isVariadic; }

    [[nodiscard]] CallingConvention callingConvention(Type type) const;

    [[nodiscard]] Type errorSet(Type type) const { return info(type).errors; }

    [[nodiscard]] Name name(Type type) const { return named(type).name; }

    [[nodiscard]] bool isDefined(Type type) const { return named(type).isDefined; }

    [[nodiscard]] std::span<const Field> fields(Type type) const { return named(type).fields; }

    [[nodiscard]] const RecordOptions& recordOptions(Type type) const
    {
        return named(type).options;
    }

    [[nodiscard]] std::span<const Enumerator> enumerators(Type type) const
    {
        return named(type).enumerators;
    }

    [[nodiscard]] std::span<const VariantCase> variantCases(Type type) const
    {
        return named(type).cases;
    }

    [[nodiscard]] std::span<const Name> errors(Type type) const { return named(type).errors; }

    [[nodiscard]] bool isInteger(Type type) const;

    [[nodiscard]] bool isNamed(Type type) const { return kind(type) >= TypeKind::Struct; }

    [[nodiscard]] std::size_t size() const { return types.size(); }

    // The type as written in HIL.
    [[nodiscard]] std::string toString(Type type) const;

private:
    // The meaning of each member depends on the kind. Unused members keep their default, so
    // comparing all members compares the types.
    struct Info
    {
        TypeKind kind;
        std::uint8_t detail = 0; // Signedness, float kind, address space or calling convention.
        bool isConst = false;
        bool isNullable = false;
        bool isScalable = false;
        bool isVariadic = false;
        std::uint32_t alignmentOrBits = 0;
        Type element = {};
        Type errors = {};
        std::uint64_t count = 0; // For named types, the position in `namedTypes`.
        std::span<const Type> members = {};

        bool operator==(const Info& other) const;
    };

    struct NamedType
    {
        Name name;
        bool isDefined = false;
        RecordOptions options = {};
        std::span<const Field> fields = {};
        Type backing = {}; // The integer behind an enum.
        std::vector<Enumerator> enumerators = {};
        std::span<const VariantCase> cases = {};
        std::span<const Name> errors = {};
    };

    static std::uint64_t hashInfo(const Info& info);
    Type intern(Info info);
    Type declare(TypeKind kind, Name name);
    NamedType& define(Type type);

    [[nodiscard]] const Info& info(Type type) const { return types[type.index()]; }

    [[nodiscard]] const NamedType& named(Type type) const;
    void append(std::string& text, Type type) const;
    void appendList(std::string& text, std::span<const Type> list) const;

    StringInterner* names;
    Arena storage;
    SmallVector<Info, 0> types;
    SmallVector<NamedType, 0> namedTypes;
    HashIndex index;
    Type voidHandle;
    Type neverHandle;
    Type boolHandle;
};

} // namespace blitz
