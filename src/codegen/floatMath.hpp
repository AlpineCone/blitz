#pragma once

#include "codegen/wordMath.hpp"

#include <initializer_list>
#include <span>

namespace blitz::codegen
{

// Whether processors have to be helped with all operations on the type.
[[nodiscard]] constexpr bool isSoftFloat(lil::Type type)
{
    return type.holdsFloats() && type.floatKind() != FloatKind::F32 &&
           type.floatKind() != FloatKind::F64;
}

// The integer with the same bits.
[[nodiscard]] inline lil::Type bitsType(lil::Type type)
{
    return lil::Type::integer(floatFormat(type.floatKind()).bits);
}

// Writes operations on floats as calls to the runtime library. Values of `f32` and `f64` are
// themselves, and those of other types are the words of their bits.
class FloatMath
{
public:
    using Opcode = lil::Opcode;
    using Type = lil::Type;
    using Value = lil::Value;

    FloatMath(lil::Function& target, lil::Builder& writer, ScratchMemory& memory, WordMath& words)
        : function(target), builder(writer), scratch(memory), math(words)
    {}

    // An operation whose operands are all of this type.
    Words apply(const lil::InstructionInfo& info, Type type, std::span<const Words> operands);
    Words convert(Type from, Type to, const Words& value);
    Words fromInteger(Type from, Type to, const Words& value, Signedness signedness);
    Words toInteger(const lil::InstructionInfo& info, Type from, const Words& value);

    // The bits of a float as an integer, and back.
    Words toBits(Type type, const Words& value);
    Words fromBits(Type type, const Words& bits);

private:
    // Adds the parts of the operands to the arguments of a call.
    Words call(RuntimeFunction callee, std::initializer_list<Value> first,
               std::initializer_list<const Words*> floats, std::initializer_list<Value> rest = {});
    // The bits in two words, and back.
    Words widened(Type type, const Words& value);
    Words narrowed(Type type, const Words& bits);

    Value kindOf(Type type) { return math.number(static_cast<std::int64_t>(type.floatKind())); }

    Words changeSign(const lil::InstructionInfo& info, Type type, std::span<const Words> operands);
    Value compare(lil::FloatPredicate predicate, Type type, const Words& left, const Words& right);

    lil::Function& function;
    lil::Builder& builder;
    ScratchMemory& scratch;
    WordMath& math;
};

} // namespace blitz::codegen
