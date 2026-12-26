#include "hil/callInterface.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace blitz::hil
{
namespace
{

constexpr std::uint64_t PieceSize = 8;
constexpr std::size_t MostPieces = 2;
constexpr std::size_t GeneralRegisters = 6;
constexpr std::size_t VectorRegisters = 8;

// How the System V convention for x86-64 passes the bytes of a struct. Each eight bytes travel
// in a vector register if they only hold floats, and otherwise in a general one.
class Classifier
{
public:
    Classifier(const Module& owner, Shapes& ownShapes) : module(owner), shapes(ownShapes) {}

    // Fails if the struct has to be in memory.
    std::optional<PassPlan> classify(Type type)
    {
        const Shape& shape = shapes.of(type);
        if (shape.size > MostPieces * PieceSize || !visit(type, 0))
        {
            return std::nullopt;
        }
        PassPlan plan = {.mode = PassMode::Pieces};
        for (std::uint64_t offset = 0; offset < shape.size; offset += PieceSize)
        {
            const Piece& piece = pieces[offset / PieceSize];
            const std::uint64_t size = std::min(shape.size - offset, PieceSize);
            const lil::Type passed =
                piece.isGeneral
                    ? (piece.pointer.isValid() ? piece.pointer : lil::Type::integer(PieceSize * 8))
                : size <= 4 ? lil::Type::floatingPoint(FloatKind::F32)
                            : lil::Type::floatingPoint(FloatKind::F64);
            plan.pieces.push({.type = passed, .offset = offset});
        }
        return plan;
    }

private:
    struct Piece
    {
        bool isGeneral = false;
        lil::Type pointer = {}; // When a pointer fills the piece.
    };

    bool visitScalar(lil::Type type, std::uint64_t offset)
    {
        const lil::Type element = type.element();
        const std::uint64_t size = lil::memoryLayout(type, module.layout).size;
        if (type.isVector() || (element.holdsFloats() && size > PieceSize) ||
            (size != 0 && offset % std::min<std::uint64_t>(size, PieceSize) != 0))
        {
            // `f80` and unaligned members go to memory. Vectors and `f128` are not used yet.
            return false;
        }
        for (std::uint64_t part = offset / PieceSize; part * PieceSize < offset + size; ++part)
        {
            pieces[part].isGeneral |= !element.holdsFloats();
        }
        if (element.holdsPointers())
        {
            pieces[offset / PieceSize].pointer = element;
        }
        return true;
    }

    bool visit(Type type, std::uint64_t offset)
    {
        const TypeTable& types = module.types;
        if (const lil::Type scalar = shapes.scalar(type); scalar.isValid())
        {
            return visitScalar(scalar, offset);
        }
        const auto offsets = [&](std::size_t index)
        { return offset + (*module.typeLayouts.partOffsets(type))[index] / 8; };
        switch (types.kind(type))
        {
        case TypeKind::Void:
            return true;
        case TypeKind::Slice:
            return visitScalar(lil::Type::pointer(), offset) &&
                   visitScalar(lil::Type::integer(module.layout.pointerBits()), offsets(1));
        case TypeKind::ErrorResult:
            return visitScalar(lil::Type::integer(ErrorCodeBits), offset) &&
                   visit(types.element(type), offsets(1));
        case TypeKind::Tuple:
            for (std::size_t index = 0; index < types.members(type).size(); ++index)
            {
                if (!visit(types.members(type)[index], offsets(index)))
                {
                    return false;
                }
            }
            return true;
        case TypeKind::Struct:
        case TypeKind::Union:
            if (types.recordOptions(type).order == FieldOrder::Packed)
            {
                return visitPacked(type, offset);
            }
            for (std::size_t index = 0; index < types.fields(type).size(); ++index)
            {
                if (!visit(types.fields(type)[index].type, offsets(index)))
                {
                    return false;
                }
            }
            return true;
        case TypeKind::Array:
        {
            const std::uint64_t stride = shapes.of(types.element(type)).size;
            for (std::uint64_t index = 0; index < types.count(type); ++index)
            {
                if (!visit(types.element(type), offset + index * stride))
                {
                    return false;
                }
            }
            return true;
        }
        case TypeKind::Variant:
        {
            visitScalar(lil::Type::integer(module.typeLayouts.variantTagBits(type)), offset);
            return std::ranges::all_of(types.variantCases(type), [&](const VariantCase& item)
            { return visit(item.payload, offsets(1)); });
        }
        default:
            return visitBytes(type, offset);
        }
    }

    // C sees fields that do not fill whole bytes as bit-fields, and all others as normal fields
    // that may not be aligned.
    bool visitPacked(Type type, std::uint64_t offset)
    {
        const auto offsets = *module.typeLayouts.partOffsets(type);
        for (std::size_t index = 0; index < offsets.size(); ++index)
        {
            const Type field = module.types.fields(type)[index].type;
            const std::uint64_t bits = *module.typeLayouts.packedBits(field);
            const bool isWhole = offsets[index] % 8 == 0 && bits == shapes.of(field).size * 8;
            if (isWhole && !visit(field, offset + offsets[index] / 8))
            {
                return false;
            }
        }
        return visitBytes(type, offset);
    }

    bool visitBytes(Type type, std::uint64_t offset)
    {
        for (std::uint64_t index = 0; index < shapes.of(type).size; ++index)
        {
            pieces[(offset + index) / PieceSize].isGeneral = true;
        }
        return true;
    }

    const Module& module;
    Shapes& shapes;
    std::array<Piece, MostPieces + 1> pieces;
};

class Planner
{
public:
    Planner(const Module& owner, Shapes& ownShapes, bool usesC)
        : module(owner), shapes(ownShapes), isC(usesC)
    {}

    CallInterface plan(Type function, std::span<const Type> extras)
    {
        const TypeTable& types = module.types;
        const Type result = types.element(function);
        lil::Signature& signature = made.signature;
        signature.convention = isC ? lil::CallingConvention::C : lil::CallingConvention::Auto;
        signature.isVariadic = types.isVariadic(function);
        signature.neverReturns = types.kind(result) == TypeKind::Never;
        planResult(result);
        for (const Type parameter : types.members(function))
        {
            planParameter(parameter, false);
        }
        for (const Type extra : extras)
        {
            planParameter(extra, true);
        }
        return std::move(made);
    }

private:
    // Whether C sees the type as a struct.
    [[nodiscard]] bool isAggregate(Type type) const { return !shapes.scalar(type).isValid(); }

    bool checkTarget(Type type)
    {
        const Target& target = module.target;
        const bool isKnown = target.arch == Arch::X86_64 && target.os != Os::Windows;
        if (!isKnown && !made.problem)
        {
            made.problem = std::format("passing `{}` to and from C on this target",
                                       module.types.toString(type));
        }
        return isKnown;
    }

    void planResult(Type type)
    {
        const Shape& shape = shapes.of(type);
        lil::Signature& signature = made.signature;
        if (isC && isAggregate(type) && shape.size != 0 && checkTarget(type))
        {
            if (const auto plan = Classifier(module, shapes).classify(type))
            {
                made.result = *plan;
                for (const Leaf& piece : plan->pieces)
                {
                    signature.results.push(piece.type);
                }
                return;
            }
            made.result.mode = PassMode::Pointer;
            signature.parameters.push({.type = lil::Type::pointer(),
                                       .pass = lil::PassKind::StructReturn,
                                       .alignment = static_cast<std::uint32_t>(shape.alignment),
                                       .size = shape.size});
            generalCount = 1;
            return;
        }
        if (shape.isMemory)
        {
            made.result.mode = PassMode::Pointer;
            signature.parameters.push({.type = lil::Type::pointer()});
            return;
        }
        for (const Leaf& leaf : shape.leaves)
        {
            signature.results.push(leaf.type);
        }
    }

    void planParameter(Type type, bool isExtra)
    {
        const Shape& shape = shapes.of(type);
        SmallVector<lil::Parameter, 4>& parameters = made.signature.parameters;
        const auto addValue = [&](const lil::Parameter& parameter)
        {
            (parameter.type.isFloat() ? vectorCount : generalCount) += 1;
            // The signature does not list the extra arguments.
            if (!isExtra)
            {
                parameters.push(parameter);
            }
        };
        if (isC && isAggregate(type) && shape.size != 0 && checkTarget(type))
        {
            const auto plan = Classifier(module, shapes).classify(type);
            if (plan && fitsRegisters(*plan))
            {
                made.parameters.push(*plan);
                for (const Leaf& piece : plan->pieces)
                {
                    addValue({.type = piece.type});
                }
                return;
            }
            if (isExtra)
            {
                made.problem = std::format("passing `{}` to a function with `...`",
                                           module.types.toString(type));
            }
            made.parameters.push({.mode = PassMode::Pointer});
            parameters.push(
                {.type = lil::Type::pointer(),
                 .pass = lil::PassKind::ByValue,
                 .alignment = static_cast<std::uint32_t>(std::max(shape.alignment, PieceSize)),
                 .size = shape.size});
            return;
        }
        if (shape.isMemory)
        {
            made.parameters.push({.mode = PassMode::Pointer});
            addValue({.type = lil::Type::pointer()});
            return;
        }
        made.parameters.emplace();
        for (const Leaf& leaf : shape.leaves)
        {
            addValue({.type = leaf.type, .extension = isC ? extensionOf(type) : NoExtension});
        }
    }

    [[nodiscard]] bool fitsRegisters(const PassPlan& plan) const
    {
        const auto vectors = static_cast<std::size_t>(std::ranges::count_if(
            plan.pieces, [](const Leaf& piece) { return piece.type.isFloat(); }));
        return vectorCount + vectors <= VectorRegisters &&
               generalCount + plan.pieces.size() - vectors <= GeneralRegisters;
    }

    static constexpr lil::Extension NoExtension = lil::Extension::None;

    // C compilers expect small integers to fill 32 bits.
    [[nodiscard]] lil::Extension extensionOf(Type type) const
    {
        const TypeTable& types = module.types;
        if (types.kind(type) == TypeKind::Bool)
        {
            return lil::Extension::Zero;
        }
        const Type number = types.kind(type) == TypeKind::Enum ? types.element(type) : type;
        if (types.kind(number) != TypeKind::Int || types.intBits(number) >= 32)
        {
            return NoExtension;
        }
        return types.signedness(number) == Signedness::Signed ? lil::Extension::Sign
                                                              : lil::Extension::Zero;
    }

    const Module& module;
    Shapes& shapes;
    bool isC;
    std::size_t generalCount = 0;
    std::size_t vectorCount = 0;
    CallInterface made;
};

} // namespace

CallInterface makeInterface(const Module& module, Shapes& shapes, Type function, bool isC,
                            std::span<const Type> extras)
{
    return Planner(module, shapes, isC).plan(function, extras);
}

} // namespace blitz::hil
