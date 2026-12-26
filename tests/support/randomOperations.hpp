#pragma once

#include "blitz/lil/builder.hpp"
#include "blitz/lil/module.hpp"
#include "support/test.hpp"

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
    // Portable programs give the same results on every correct implementation, and only use
    // types that all code generators support. So they have no poison, and never look at the bits
    // of a NaN that an operation made.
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
        if (isPortable)
        {
            constexpr std::uint32_t common[] = {1, 1, 3, 8, 16, 17, 31, 32, 32, 33, 63, 64, 64};
            return random.below(4) == 0
                       ? Type::floatingPoint(random.flip() ? FloatKind::F32 : FloatKind::F64)
                       : Type::integer(common[random.below(std::size(common))]);
        }
        constexpr std::uint32_t widths[] = {1, 1, 3, 8, 17, 32, 64, 64, 128, 200};
        return random.below(3) == 0 ? Type::floatingPoint(static_cast<FloatKind>(random.below(6)))
                                    : Type::integer(widths[random.below(std::size(widths))]);
    }

    Type anyType()
    {
        const Type scalar = anyScalar();
        const std::uint64_t choice = isPortable ? 0 : random.below(8);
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
            const std::uint64_t words[] = {random.next(), random.next()};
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
            (opcode == Opcode::ByteSwap && type.intWidth() % 8 != 0) ||
            // The processor needs a feature for this one.
            (isPortable &&
             (opcode == Opcode::VScale ||
              (opcode == Opcode::Fma && type == Type::floatingPoint(FloatKind::F64)))))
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
                const std::uint64_t choice = random.below(7);
                lanes.push(choice == 6 ? lil::PoisonLane : static_cast<std::uint32_t>(choice));
            }
            values.push_back(builder.shuffle(pick(source), pick(source), lanes));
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
            const Type wanted =
                rule == lil::TypeRule::Condition
                    ? (random.flip() ? Type::boolean() : type.withElement(Type::boolean()))
                : rule == lil::TypeRule::Free ? sourceType(opcode, type)
                                              : typeForRule(rule, type, 64);
            if (!wanted.isValid() || (isPortable && wanted.isVector()))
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
            if (function->type(value).holdsFloats() && opcode != Opcode::Bitcast)
            {
                inexact.insert(value.index());
            }
            if (random.flip())
            {
                function->setName(value, random.flip() ? "value" : "x.y");
            }
        }
        return true;
    }

    Function* function = nullptr; // The one in progress.
    std::vector<Value> values;    // All that the next operation may use.
    std::set<std::uint32_t> inexact;
    bool isPortable;
};

} // namespace blitz::testing
