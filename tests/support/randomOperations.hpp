#pragma once

#include "blitz/lil/builder.hpp"
#include "blitz/lil/module.hpp"
#include "support/test.hpp"

#include <bit>
#include <cstdint>
#include <iterator>
#include <set>
#include <vector>

namespace blitz::testing
{

// Makes random pure operations and remembers their results, for tests that build functions.
class OperationGenerator
{
public:
    // Portable programs give the same results on every correct implementation. So they have no
    // poison, and never look at the bits of a NaN that an operation made.
    OperationGenerator(std::uint64_t seed, bool makesPortable)
        : random(seed), isPortable(makesPortable)
    {}

    Random random;

protected:
    using Block = lil::Block;
    using Builder = lil::Builder;
    using Function = lil::Function;
    using Opcode = lil::Opcode;
    using Type = lil::Type;
    using Value = lil::Value;

    Type anyScalar()
    {
        if (isPortable && (!usesAllTypes || random.below(3) != 0))
        {
            constexpr std::uint32_t common[] = {1, 1, 3, 8, 16, 17, 31, 32, 32, 33, 63, 64, 64};
            return random.below(4) == 0
                       ? Type::floatingPoint(random.flip() ? FloatKind::F32 : FloatKind::F64)
                       : Type::integer(common[random.below(std::size(common))]);
        }
        if (isPortable)
        {
            constexpr std::uint32_t wide[] = {65, 100, 128, 128, 192, 200, 320};
            return random.flip() ? Type::floatingPoint(static_cast<FloatKind>(random.below(6)))
                                 : Type::integer(wide[random.below(std::size(wide))]);
        }
        constexpr std::uint32_t widths[] = {1, 1, 3, 8, 17, 32, 64, 64, 128, 200};
        return random.below(3) == 0 ? Type::floatingPoint(static_cast<FloatKind>(random.below(6)))
                                    : Type::integer(widths[random.below(std::size(widths))]);
    }

    Type anyType()
    {
        const Type scalar = anyScalar();
        if (isPortable)
        {
            constexpr std::uint32_t counts[] = {1, 2, 2, 3, 4, 4, 5, 8, 16};
            const std::uint64_t kind = usesAllTypes ? random.below(16) : 0;
            return kind < 10    ? scalar
                   : kind == 10 ? Type::vector(scalar, 2, true)
                                : Type::vector(scalar, counts[random.below(std::size(counts))]);
        }
        const std::uint64_t choice = random.below(8);
        return choice < 5    ? scalar
               : choice == 5 ? Type::vector(scalar, 2, true)
                             : Type::vector(scalar, static_cast<std::uint32_t>(choice - 4));
    }

    Value scalarConstant(Type type)
    {
        if (!isPortable && random.below(20) == 0)
        {
            return function->poison(type);
        }
        if (type.isFloat())
        {
            const std::uint32_t width = floatFormat(type.floatKind()).bits;
            std::uint64_t words[] = {random.next(), random.next()};
            if (isPortable && type.floatKind() == FloatKind::F80)
            {
                // Processors reject numbers without the leading one.
                words[0] |= std::uint64_t{1} << 63;
                words[1] |= 1;
            }
            constexpr double usual[] = {0.0, -0.0, 1.0, -2.5, 1e6, 0.1};
            return random.flip()
                       ? function->floatConstant(type, usual[random.below(std::size(usual))])
                       : function->floatConstant(
                             type, FloatValue::fromBits(type.floatKind(), {width, words}));
        }
        if (random.flip())
        {
            return function->intConstant(type, static_cast<std::int64_t>(random.below(5)) - 2);
        }
        std::vector<std::uint64_t> words((type.intWidth() + 63) / 64);
        for (std::uint64_t& word : words)
        {
            word = random.next();
        }
        return function->intConstant(type, WideInt(type.intWidth(), words));
    }

    Value constant(Type type)
    {
        if (!type.isVector())
        {
            return scalarConstant(type);
        }
        if (type.isScalable() || random.below(3) == 0)
        {
            return function->splatConstant(type, scalarConstant(type.element()));
        }
        SmallVector<Value, 4> lanes;
        for (std::uint32_t lane = 0; lane < type.laneCount(); ++lane)
        {
            lanes.push(scalarConstant(type.element()));
        }
        return function->vectorConstant(type, lanes);
    }

    // A value of the type that already exists, or else a constant. An exact one is never a NaN
    // with unspecified bits.
    Value pick(Type type, bool needsExact = false)
    {
        for (std::size_t tries = 0; tries < 12 && !values.empty(); ++tries)
        {
            const Value value = values[random.below(values.size())];
            if (function->type(value) == type && !(needsExact && inexact.contains(value.index())))
            {
                return value;
            }
        }
        return constant(type);
    }

    // A type that the conversion accepts as its source, or an invalid one.
    Type sourceType(Opcode opcode, Type type)
    {
        const Type other = type.withElement(anyScalar());
        switch (opcode)
        {
        case Opcode::Bitcast:
            return Type::integer(type.elementBits(64)) == type.element()
                       ? type.withElement(floatOfSize(type.intWidth()))
                       : type.withElement(Type::integer(type.elementBits(64)));
        case Opcode::Trunc:
            return other.holdsInts() && other.intWidth() > type.intWidth() ? other : Type();
        case Opcode::SExt:
        case Opcode::ZExt:
            return other.holdsInts() && other.intWidth() < type.intWidth() ? other : Type();
        case Opcode::FConvert:
            return other.holdsFloats() && other != type ? other : Type();
        case Opcode::IToFS:
        case Opcode::IToFU:
            return other.holdsInts() ? other : Type();
        case Opcode::FToIS:
        case Opcode::FToIU:
            return other.holdsFloats() ? other : Type();
        default:
            return {};
        }
    }

    static Type floatOfSize(std::uint32_t bits)
    {
        return bits == 32    ? Type::floatingPoint(FloatKind::F32)
               : bits == 64  ? Type::floatingPoint(FloatKind::F64)
               : bits == 128 ? Type::floatingPoint(FloatKind::F128)
                             : Type::integer(bits);
    }

    lil::Flags anyFlags(lil::Flags allowed)
    {
        lil::Flags chosen;
        if (isPortable)
        {
            return chosen;
        }
        for (std::uint32_t bit = 0; bit < 17; ++bit)
        {
            const lil::Flag flag = static_cast<lil::Flag>(1U << bit);
            if (allowed.has(flag) && random.below(6) == 0)
            {
                chosen |= flag;
            }
        }
        return chosen;
    }

    void addOperations(Builder& builder, std::size_t count)
    {
        for (std::size_t made = 0; made < count;)
        {
            const auto opcode = static_cast<Opcode>(1 + random.below(lil::OpcodeCount - 1));
            made += static_cast<std::size_t>(addOperation(builder, opcode));
        }
    }

    // Returns false when the random choices do not fit together.
    bool addOperation(Builder& builder, Opcode opcode)
    {
        const lil::OperationInfo& operation = operationInfo(opcode);
        const Type type = anyType();
        if (!operation.isPure() || !acceptsType(operation, type) ||
            (opcode == Opcode::ByteSwap && type.intWidth() % 8 != 0))
        {
            return false;
        }
        if (opcode == Opcode::Shuffle)
        {
            if (type.isScalable())
            {
                return false;
            }
            const Type source = Type::vector(type.element(), 3);
            SmallVector<std::uint32_t, 4> lanes;
            for (std::uint32_t lane = 0; lane < type.laneCount(); ++lane)
            {
                const std::uint64_t choice = random.below(isPortable ? 6 : 7);
                lanes.push(choice == 6 ? lil::PoisonLane : static_cast<std::uint32_t>(choice));
            }
            values.push_back(builder.shuffle(pick(source), pick(source), lanes));
            noteResult(values.back());
            return true;
        }
        lil::InstructionInfo info{
            .opcode = opcode, .flags = anyFlags(operation.flags), .type = type};
        if (operation.detail != lil::DetailKind::None)
        {
            info.detail =
                static_cast<std::uint8_t>(random.below(detailNames(operation.detail).size()));
        }
        if (opcode == Opcode::Reduce)
        {
            const auto kind = info.detailAs<lil::CombineKind>();
            const bool isFloat =
                detailNames(lil::DetailKind::Reduction)[info.detail].starts_with('f');
            if (isFloat != type.holdsFloats() || kind > lil::CombineKind::FMaxNum)
            {
                return false;
            }
            info.flags = {};
        }
        if (opcode == Opcode::FClass)
        {
            info.immediate = 1 + random.below(1023);
        }
        SmallVector<Value, 3> operands;
        for (std::size_t index = 0; index < operation.operandCount(); ++index)
        {
            const lil::TypeRule rule = operation.operands[index];
            if (rule == lil::TypeRule::Size && isPortable)
            {
                operands.push(anyLane(builder, type));
                continue;
            }
            const Type wanted =
                rule == lil::TypeRule::Condition
                    ? (random.flip() ? Type::boolean() : type.withElement(Type::boolean()))
                : rule == lil::TypeRule::Free ? sourceType(opcode, type)
                                              : typeForRule(rule, type, 64);
            if (!wanted.isValid())
            {
                return false;
            }
            const bool readsBits = opcode == Opcode::Bitcast || opcode == Opcode::FCopySign;
            operands.push(pick(wanted, isPortable && readsBits));
        }
        const lil::Instruction instruction = builder.emit(info, operands);
        for (const Value value : function->results(instruction))
        {
            values.push_back(value);
            if (opcode != Opcode::Bitcast)
            {
                noteResult(value);
            }
            if (random.flip())
            {
                function->setName(value, random.flip() ? "value" : "x.y");
            }
        }
        return true;
    }

    // The position of a lane that exists.
    Value anyLane(Builder& builder, Type vector)
    {
        const Type word = Type::integer(64);
        const std::uint32_t count = vector.laneCount();
        if (std::has_single_bit(count) && random.flip())
        {
            return builder.bitAnd(pick(word), function->intConstant(word, count - 1));
        }
        return function->intConstant(word, static_cast<std::int64_t>(random.below(count)));
    }

    // Remembers that a value may be a NaN with unspecified bits.
    void noteResult(Value value)
    {
        if (function->type(value).holdsFloats())
        {
            inexact.insert(value.index());
        }
    }

    Function* function = nullptr; // The one in progress.
    std::vector<Value> values;    // All that the next operation may use.
    std::set<std::uint32_t> inexact;
    bool isPortable;
    bool usesAllTypes = false; // Instead of only those that every processor has. For portable ones.
};

} // namespace blitz::testing
