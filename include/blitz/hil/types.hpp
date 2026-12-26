#pragma once

#include "blitz/base/listView.hpp"
#include "blitz/hil/module.hpp"

#include <cstdint>
#include <string_view>

namespace blitz::hil
{

struct FieldSpec
{
    std::string_view name;
    Type type;
    std::uint32_t alignment = 0; // Zero means the natural alignment.
};

struct CaseSpec
{
    std::string_view name;
    Type payload; // `nothing` for a case without a value, or a tuple for several values.
};

struct EnumeratorSpec
{
    std::string_view name;
    std::int64_t value;
};

// Short names for the types of a module.
class Types
{
public:
    explicit Types(Module& owner);

    const Type i8, i16, i32, i64, i128, isize;
    const Type u8, u16, u32, u64, u128, usize;
    const Type f16, f32, f64, f128;
    const Type boolean, nothing, never;

    // The integer types of other widths, such as `u5`.

    [[nodiscard]] Type signedInt(std::uint32_t bits) const;
    [[nodiscard]] Type unsignedInt(std::uint32_t bits) const;

    [[nodiscard]] Type pointer(Type target) const;
    [[nodiscard]] Type constPointer(Type target) const;
    // Pointers that may be null.
    [[nodiscard]] Type nullable(Type target) const;
    [[nodiscard]] Type nullableConst(Type target) const;
    [[nodiscard]] Type slice(Type element) const;
    [[nodiscard]] Type constSlice(Type element) const;
    [[nodiscard]] Type array(std::uint64_t count, Type element) const;
    [[nodiscard]] Type vector(std::uint64_t count, Type element) const;
    [[nodiscard]] Type tuple(ListView<Type> members) const;
    // A pointer to a function.
    [[nodiscard]] Type function(Type result, ListView<Type> parameters) const;
    // A value of one type or an error of the other.
    [[nodiscard]] Type errorResult(Type errors, Type value) const;

    // Named types. Names must be new.

    [[nodiscard]] Type structure(std::string_view name, ListView<FieldSpec> fields,
                                 const RecordOptions& options = {}) const;
    [[nodiscard]] Type unionOf(std::string_view name, ListView<FieldSpec> fields) const;
    [[nodiscard]] Type variant(std::string_view name, ListView<CaseSpec> cases) const;
    [[nodiscard]] Type enumeration(std::string_view name, Type integer,
                                   ListView<EnumeratorSpec> enumerators) const;
    [[nodiscard]] Type errorSet(std::string_view name, ListView<std::string_view> errors) const;

    // For types that refer to themselves: declare first, then define.

    [[nodiscard]] Type declareStructure(std::string_view name) const;
    void defineStructure(Type type, ListView<FieldSpec> fields,
                         const RecordOptions& options = {}) const;

private:
    Module& module;
};

} // namespace blitz::hil
