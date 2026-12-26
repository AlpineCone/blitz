// Compares LIL arithmetic with plain host arithmetic, for every input of small widths.

#include "blitz/lil/builder.hpp"
#include "blitz/lil/evaluate.hpp"
#include "blitz/lil/module.hpp"
#include "support/test.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace blitz::testing
{
namespace
{

using namespace lil;

// One operand, read both ways.
struct Number
{
    std::int64_t asUnsigned;
    std::int64_t asSigned;
};

struct Input
{
    int width;
    Number a;
    Number b;
    Number c;

    [[nodiscard]] std::int64_t size() const { return std::int64_t{1} << width; }

    // Whether an exact result fits the type.
    [[nodiscard]] bool fits(std::int64_t exact, bool isSigned) const
    {
        return isSigned ? exact >= -size() / 2 && exact < size() / 2 : exact >= 0 && exact < size();
    }

    [[nodiscard]] std::int64_t clamp(std::int64_t exact, bool isSigned) const
    {
        const std::int64_t low = isSigned ? -size() / 2 : 0;
        return std::min(std::max(exact, low), low + size() - 1);
    }
};

// What an operation should do. Values are compared modulo the width.
struct Expected
{
    std::optional<std::int64_t> value = {}; // Nothing means poison.
    std::int64_t second = 0;
    std::optional<TrapReason> trap = {};
    bool isUndefined = false;
};

constexpr Expected Poison = {};

struct Rule
{
    Opcode opcode;
    Flags flags;
    std::function<Expected(const Input&)> expect;
};

using Exact = std::int64_t (*)(std::int64_t, std::int64_t);

// Adds all variants of add, sub or mul.
void addArithmetic(std::vector<Rule>& rules, Exact exact, Opcode wrapping, Opcode trapS,
                   Opcode trapU, Opcode satS, Opcode satU, Opcode overflowS, Opcode overflowU)
{
    const auto unsignedExact = [=](const Input& in)
    { return exact(in.a.asUnsigned, in.b.asUnsigned); };
    const auto signedExact = [=](const Input& in) { return exact(in.a.asSigned, in.b.asSigned); };
    rules.push_back({wrapping, {}, [=](const Input& in) { return Expected{unsignedExact(in)}; }});
    rules.push_back({wrapping, Flag::NoUnsignedWrap, [=](const Input& in)
    { return in.fits(unsignedExact(in), false) ? Expected{unsignedExact(in)} : Poison; }});
    rules.push_back({wrapping, Flag::NoSignedWrap, [=](const Input& in)
    { return in.fits(signedExact(in), true) ? Expected{signedExact(in)} : Poison; }});
    for (const bool isSigned : {false, true})
    {
        const auto result = [=](const Input& in)
        { return isSigned ? signedExact(in) : unsignedExact(in); };
        rules.push_back({isSigned ? trapS : trapU,
                         {},
                         [=](const Input& in)
        {
            return in.fits(result(in), isSigned) ? Expected{result(in)}
                                                 : Expected{.trap = TrapReason::Overflow};
        }});
        rules.push_back({isSigned ? satS : satU,
                         {},
                         [=](const Input& in)
        { return Expected{in.clamp(result(in), isSigned)}; }});
        rules.push_back({isSigned ? overflowS : overflowU,
                         {},
                         [=](const Input& in)
        { return Expected{result(in), in.fits(result(in), isSigned) ? 0 : 1}; }});
    }
}

void addDivision(std::vector<Rule>& rules, Opcode opcode, bool isSigned, bool isRemainder)
{
    for (const bool isUnchecked : {false, true})
    {
        const Flags flags = isUnchecked ? Flags(Flag::Unchecked) : Flags();
        const auto expect = [=](const Input& in, bool isExact)
        {
            const std::int64_t left = isSigned ? in.a.asSigned : in.a.asUnsigned;
            const std::int64_t right = isSigned ? in.b.asSigned : in.b.asUnsigned;
            if (right == 0)
            {
                return isUnchecked ? Expected{.isUndefined = true}
                                   : Expected{.trap = TrapReason::DivideByZero};
            }
            if (isRemainder)
            {
                return Expected{left % right};
            }
            if (!in.fits(left / right, isSigned))
            {
                return isUnchecked ? Expected{.isUndefined = true}
                                   : Expected{.trap = TrapReason::Overflow};
            }
            return isExact && left % right != 0 ? Poison : Expected{left / right};
        };
        rules.push_back({opcode, flags, [=](const Input& in) { return expect(in, false); }});
        if (!isRemainder)
        {
            rules.push_back(
                {opcode, flags | Flag::Exact, [=](const Input& in) { return expect(in, true); }});
        }
    }
}

std::int64_t floorShift(std::int64_t value, std::int64_t amount)
{
    return value >> amount; // C++20 defines this for negative numbers.
}

void addShifts(std::vector<Rule>& rules)
{
    using enum Opcode;
    for (const bool inRange : {false, true})
    {
        const Flags flags = inRange ? Flags(Flag::InRange) : Flags();
        const auto add = [&](Opcode opcode, Flags more, auto compute)
        {
            rules.push_back({opcode, flags | more, [=](const Input& in)
            {
                return inRange && in.b.asUnsigned >= in.width
                           ? Poison
                           : compute(in, in.b.asUnsigned % in.width);
            }});
        };
        using Amount = std::int64_t;
        add(Shl, {}, [](const Input& in, Amount by) { return Expected{in.a.asUnsigned << by}; });
        add(Shl, Flag::NoUnsignedWrap, [](const Input& in, Amount by)
        {
            const std::int64_t exact = in.a.asUnsigned << by;
            return in.fits(exact, false) ? Expected{exact} : Poison;
        });
        add(Shl, Flag::NoSignedWrap, [](const Input& in, Amount by)
        {
            const std::int64_t exact = in.a.asSigned * (std::int64_t{1} << by);
            return in.fits(exact, true) ? Expected{exact} : Poison;
        });
        for (const bool isExact : {false, true})
        {
            const Flags exactFlag = isExact ? Flags(Flag::Exact) : Flags();
            const auto shift = [=](const Input& in, std::int64_t value, Amount by)
            {
                const bool loses = in.a.asUnsigned % (std::int64_t{1} << by) != 0;
                return isExact && loses ? Poison : Expected{floorShift(value, by)};
            };
            add(ShrU, exactFlag,
                [=](const Input& in, Amount by) { return shift(in, in.a.asUnsigned, by); });
            add(ShrS, exactFlag,
                [=](const Input& in, Amount by) { return shift(in, in.a.asSigned, by); });
        }
    }
    const auto join = [](const Input& in, const Number& high, const Number& low)
    { return high.asUnsigned << in.width | low.asUnsigned; };
    rules.push_back({RotL,
                     {},
                     [=](const Input& in)
    {
        const std::int64_t by = in.b.asUnsigned % in.width;
        return Expected{floorShift(join(in, in.a, in.a) << by, in.width)};
    }});
    rules.push_back({RotR,
                     {},
                     [=](const Input& in)
    { return Expected{floorShift(join(in, in.a, in.a), in.b.asUnsigned % in.width)}; }});
    rules.push_back({FunnelL,
                     {},
                     [=](const Input& in)
    {
        const std::int64_t by = in.c.asUnsigned % in.width;
        return Expected{floorShift(join(in, in.a, in.b) << by, in.width)};
    }});
    rules.push_back({FunnelR,
                     {},
                     [=](const Input& in)
    { return Expected{floorShift(join(in, in.a, in.b), in.c.asUnsigned % in.width)}; }});
}

void addBits(std::vector<Rule>& rules)
{
    using enum Opcode;
    const auto add = [&](Opcode opcode, auto compute)
    { rules.push_back({opcode, {}, [=](const Input& in) { return Expected{compute(in)}; }}); };
    const auto bits = [](const Input& in) { return static_cast<std::uint64_t>(in.a.asUnsigned); };
    add(And, [](const Input& in) { return in.a.asUnsigned & in.b.asUnsigned; });
    add(Or, [](const Input& in) { return in.a.asUnsigned | in.b.asUnsigned; });
    add(Xor, [](const Input& in) { return in.a.asUnsigned ^ in.b.asUnsigned; });
    add(MinS, [](const Input& in) { return std::min(in.a.asSigned, in.b.asSigned); });
    add(MaxS, [](const Input& in) { return std::max(in.a.asSigned, in.b.asSigned); });
    add(MinU, [](const Input& in) { return std::min(in.a.asUnsigned, in.b.asUnsigned); });
    add(MaxU, [](const Input& in) { return std::max(in.a.asUnsigned, in.b.asUnsigned); });
    add(Abs, [](const Input& in) { return std::abs(in.a.asSigned); });
    add(PopCount, [=](const Input& in) { return std::int64_t{std::popcount(bits(in))}; });
    add(Clz,
        [=](const Input& in) { return std::int64_t{std::countl_zero(bits(in)) - 64 + in.width}; });
    add(Ctz, [=](const Input& in)
    { return std::int64_t{std::min(std::countr_zero(bits(in)), in.width)}; });
    add(BitReverse, [=](const Input& in)
    {
        std::int64_t result = 0;
        for (int bit = 0; bit < in.width; ++bit)
        {
            result |= static_cast<std::int64_t>(bits(in) >> bit & 1) << (in.width - 1 - bit);
        }
        return result;
    });
    rules.push_back({Abs, Flag::NoSignedWrap, [](const Input& in)
    {
        const std::int64_t exact = std::abs(in.a.asSigned);
        return in.fits(exact, true) ? Expected{exact} : Poison;
    }});
    for (const Opcode opcode : {Clz, Ctz})
    {
        rules.push_back({opcode, Flag::NonZero, [=](const Input& in)
        {
            const int zeros = opcode == Clz ? std::countl_zero(bits(in)) - 64 + in.width
                                            : std::countr_zero(bits(in));
            return in.a.asUnsigned == 0 ? Poison : Expected{zeros};
        }});
    }
    rules.push_back({MulWideU,
                     {},
                     [](const Input& in)
    {
        const std::int64_t exact = in.a.asUnsigned * in.b.asUnsigned;
        return Expected{exact, floorShift(exact, in.width)};
    }});
    rules.push_back({MulWideS,
                     {},
                     [](const Input& in)
    {
        const std::int64_t exact = in.a.asSigned * in.b.asSigned;
        return Expected{exact, floorShift(exact, in.width)};
    }});
    rules.push_back({AddCarry,
                     {},
                     [](const Input& in)
    {
        const std::int64_t exact = in.a.asUnsigned + in.b.asUnsigned + in.c.asUnsigned % 2;
        return Expected{exact, in.fits(exact, false) ? 0 : 1};
    }});
    rules.push_back({SubBorrow,
                     {},
                     [](const Input& in)
    {
        const std::int64_t exact = in.a.asUnsigned - in.b.asUnsigned - in.c.asUnsigned % 2;
        return Expected{exact, in.fits(exact, false) ? 0 : 1};
    }});
}

std::vector<Rule> makeRules()
{
    using enum Opcode;
    std::vector<Rule> rules;
    addArithmetic(rules, [](std::int64_t a, std::int64_t b) { return a + b; }, Add, AddTrapS,
                  AddTrapU, AddSatS, AddSatU, AddOverflowS, AddOverflowU);
    addArithmetic(rules, [](std::int64_t a, std::int64_t b) { return a - b; }, Sub, SubTrapS,
                  SubTrapU, SubSatS, SubSatU, SubOverflowS, SubOverflowU);
    addArithmetic(rules, [](std::int64_t a, std::int64_t b) { return a * b; }, Mul, MulTrapS,
                  MulTrapU, MulSatS, MulSatU, MulOverflowS, MulOverflowU);
    addDivision(rules, DivS, true, false);
    addDivision(rules, DivU, false, false);
    addDivision(rules, RemS, true, true);
    addDivision(rules, RemU, false, true);
    addShifts(rules);
    addBits(rules);
    return rules;
}

// Whether the low bits of the scalar are those of the number.
bool sameBits(const Scalar& scalar, std::int64_t number)
{
    return scalar.bits == WideInt::fromSigned(scalar.bits.width(), number);
}

const TestCase SmallWidths("LIL: integer operations match exact arithmetic", [](Test& test)
{
    constexpr int largestWidth = 4;
    const std::vector<Rule> rules = makeRules();
    Module module(Target::host());
    Function& function = module.addFunction("f", {});
    const Block block = function.addEntry();
    Builder builder(function, block);
    for (int width = 1; width <= largestWidth; ++width)
    {
        const Type type = Type::integer(static_cast<std::uint32_t>(width));
        const std::int64_t size = std::int64_t{1} << width;
        const auto number = [&](std::int64_t bits)
        { return Number{.asUnsigned = bits, .asSigned = bits < size / 2 ? bits : bits - size}; };
        for (const Rule& rule : rules)
        {
            const OperationInfo& operation = operationInfo(rule.opcode);
            const std::size_t count = operation.operandCount();
            SmallVector<Value, 3> values;
            for (std::size_t index = 0; index < count; ++index)
            {
                values.push(function.poison(typeForRule(operation.operands[index], type, 64)));
            }
            const Instruction instruction =
                builder.emit({.opcode = rule.opcode, .flags = rule.flags, .type = type}, values);
            for (std::int64_t code = 0; code < (count == 3   ? size * size * size
                                                : count == 2 ? size * size
                                                             : size);
                 ++code)
            {
                const Input input{.width = width,
                                  .a = number(code % size),
                                  .b = number(code / size % size),
                                  .c = number(code / size / size)};
                std::array<RuntimeValue, 3> operands;
                std::array<const RuntimeValue*, 3> pointers{};
                const std::array numbers{input.a.asUnsigned, input.b.asUnsigned,
                                         input.c.asUnsigned};
                for (std::size_t index = 0; index < count; ++index)
                {
                    operands[index] = RuntimeValue::integer(function.type(values[index]).intWidth(),
                                                            numbers[index]);
                    pointers[index] = &operands[index];
                }
                SmallVector<RuntimeValue, 2> results;
                const Evaluation evaluation =
                    evaluate(function, instruction, std::span(pointers).first(count), 1, results);
                const Expected expected = rule.expect(input);
                bool isRight = false;
                if (evaluation.status == EvaluationStatus::Trapped)
                {
                    isRight = expected.trap == evaluation.reason;
                }
                else if (evaluation.status == EvaluationStatus::Undefined)
                {
                    isRight = expected.isUndefined;
                }
                else if (!expected.trap && !expected.isUndefined)
                {
                    const Scalar& result = results[0].scalar();
                    isRight = expected.value
                                  ? !result.isPoison && sameBits(result, *expected.value) &&
                                        (results.size() == 1 ||
                                         sameBits(results[1].scalar(), expected.second))
                                  : result.isPoison;
                }
                test.expect(isRight,
                            std::format("{}{}.i{} on {}, {}, {}", operationName(rule.opcode, 0),
                                        toString(rule.flags), width, numbers[0], numbers[1],
                                        numbers[2]));
            }
        }
    }
});

} // namespace
} // namespace blitz::testing
