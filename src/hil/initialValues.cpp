#include "blitz/lil/interpreter.hpp"
#include "hil/constantInteger.hpp"
#include "hil/moduleLowering.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

namespace blitz::hil
{
namespace
{

// Writes values that need no calculation, which most are.
class DirectWriter
{
public:
    DirectWriter(const Module& owner, Shapes& ownShapes, InitialValue& target)
        : module(owner), types(owner.types), shapes(ownShapes), value(target)
    {}

    // Returns false for everything else. The target then holds nothing useful.
    bool write(const Body& body, Node node, std::uint64_t bitOffset)
    {
        const NodeData& item = body.data(node);
        const auto children = body.children(node);
        const lil::Type scalar = shapes.scalar(item.type);
        switch (item.kind)
        {
        case NodeKind::Zero:
        case NodeKind::Null:
        case NodeKind::Uninit:
            return true;
        case NodeKind::Bool:
            writeBits(WideInt(8, item.number), bitOffset);
            return true;
        case NodeKind::Float:
            writeBits(body.floating(node).toBits(), bitOffset);
            return true;
        case NodeKind::Text:
            writeAddress({.target = Name(item.number)}, bitOffset);
            return true;
        case NodeKind::Function:
            writeAddress({.target = Symbol(item.number)}, bitOffset);
            return true;
        case NodeKind::AddressOf:
            return writeAddressOf(body, children[0], bitOffset);
        case NodeKind::Make:
            return writeMake(body, node, bitOffset);
        case NodeKind::MakeCase:
        {
            const std::uint32_t tagBits = module.typeLayouts.variantTagBits(item.type);
            writeBits(WideInt(tagBits, item.number), bitOffset);
            return children.empty() ||
                   write(body, children[0], bitOffset + offsetsOf(item.type)[1]);
        }
        case NodeKind::Convert:
            return writeConversion(body, node, bitOffset);
        default:
            break;
        }
        const auto number = scalar.isInt() ? constantInteger(module, body, node) : std::nullopt;
        if (number)
        {
            writeBits(*number, bitOffset);
        }
        return number.has_value();
    }

private:
    [[nodiscard]] std::span<const std::uint64_t> offsetsOf(Type type) const
    {
        return *module.typeLayouts.partOffsets(type);
    }

    void writeBits(const WideInt& bits, std::uint64_t bitOffset)
    {
        const std::uint64_t end = (bitOffset + bits.width() + 7) / 8;
        if (value.bytes.size() < end)
        {
            value.bytes.resize(end);
        }
        for (std::uint32_t bit = 0; bit < bits.activeBits(); ++bit)
        {
            const std::uint64_t position = bitOffset + bit;
            value.bytes[position / 8] |=
                static_cast<std::uint8_t>((bits.bit(bit) ? 1U : 0U) << (position % 8));
        }
    }

    void writeAddress(InitialAddress address, std::uint64_t bitOffset)
    {
        address.offset = bitOffset / 8;
        writeBits(WideInt::zero(module.layout.pointerBits()), bitOffset);
        value.addresses.push_back(address);
    }

    bool writeAddressOf(const Body& body, Node place, std::uint64_t bitOffset)
    {
        std::uint64_t offset = 0;
        while (body.kind(place) != NodeKind::Global)
        {
            const Type type = body.type(body.child(place, 0));
            if (body.kind(place) == NodeKind::Member)
            {
                offset += offsetsOf(type)[body.data(place).number] / 8;
            }
            else if (body.kind(place) == NodeKind::Element && types.kind(type) == TypeKind::Array)
            {
                const auto index = constantInteger(module, body, body.child(place, 1));
                if (!index || !index->toUnsigned())
                {
                    return false;
                }
                offset += *index->toUnsigned() * shapes.of(body.type(place)).size;
            }
            else
            {
                return false;
            }
            place = body.child(place, 0);
        }
        const Symbol symbol = body.symbol(place);
        if (module.global(symbol)->isThreadLocal)
        {
            return false;
        }
        writeAddress({.target = symbol, .addend = static_cast<std::int64_t>(offset)}, bitOffset);
        return true;
    }

    bool writeMake(const Body& body, Node node, std::uint64_t bitOffset)
    {
        const NodeData& item = body.data(node);
        const auto children = body.children(node);
        const TypeKind kind = types.kind(item.type);
        if (kind == TypeKind::Union)
        {
            return write(body, children[0], bitOffset);
        }
        if (kind == TypeKind::Vector)
        {
            return false;
        }
        const std::uint64_t stride =
            kind == TypeKind::Array ? shapes.of(types.element(item.type)).size * 8 : 0;
        const auto offsets =
            kind == TypeKind::Array ? std::span<const std::uint64_t>() : offsetsOf(item.type);
        for (std::size_t index = 0; index < children.size(); ++index)
        {
            const std::uint64_t offset = kind == TypeKind::Array ? index * stride : offsets[index];
            if (!write(body, children[index], bitOffset + offset))
            {
                return false;
            }
        }
        return true;
    }

    bool writeConversion(const Body& body, Node node, std::uint64_t bitOffset)
    {
        const NodeData& item = body.data(node);
        const Node operand = body.child(node, 0);
        switch (item.detailAs<Conversion>())
        {
        case Conversion::Requalify:
        case Conversion::Pointer:
        case Conversion::ErrorToResult:
            return write(body, operand, bitOffset);
        case Conversion::ArrayToSlice:
        {
            const std::uint64_t count = types.count(types.element(body.type(operand)));
            writeBits(WideInt(module.layout.pointerBits(), count),
                      bitOffset + offsetsOf(item.type)[1]);
            return write(body, operand, bitOffset);
        }
        case Conversion::ValueToResult:
            return write(body, operand, bitOffset + offsetsOf(item.type)[1]);
        default:
        {
            const auto number = constantInteger(module, body, node);
            if (number)
            {
                writeBits(*number, bitOffset);
            }
            return number.has_value();
        }
        }
    }

    const Module& module;
    const TypeTable& types;
    Shapes& shapes;
    InitialValue& value;
};

// Runs the code of the values that are calculated.
class Evaluator
{
public:
    Evaluator(const Module& owner, std::vector<InitialValue>& target,
              const std::vector<bool>& waiting, Diagnostics& sink)
        : module(owner), values(target), pending(waiting), diagnostics(sink),
          states(owner.symbolCount())
    {}

    bool run(std::uint64_t stepLimit)
    {
        for (std::size_t index = 0; index < module.symbolCount(); ++index)
        {
            if (pending[index] && !visit(Symbol(index)))
            {
                return false;
            }
        }
        ModuleLowering lowering(module, values, diagnostics);
        const std::size_t errors = diagnostics.errorCount();
        lowering.declareSymbols(true);
        for (const Symbol function : functions)
        {
            lowering.lowerFunction(function);
        }
        std::vector<lil::Symbol> initializers;
        initializers.reserve(order.size());
        for (const Symbol global : order)
        {
            initializers.push_back(lowering.addInitializer(global));
        }
        if (diagnostics.errorCount() != errors)
        {
            return false;
        }
        lil::Interpreter interpreter(*lowering.result, {.stepLimit = stepLimit});
        for (std::size_t index = 0; index < order.size(); ++index)
        {
            const lil::Outcome outcome = interpreter.call(initializers[index], {});
            if (outcome.kind != lil::OutcomeKind::Returned)
            {
                report(order[index], describe(outcome));
                return false;
            }
        }
        return readBack(lowering, interpreter);
    }

private:
    enum class State : std::uint8_t
    {
        New,
        Open,
        Done
    };

    static std::string describe(const lil::Outcome& outcome)
    {
        switch (outcome.kind)
        {
        case lil::OutcomeKind::LimitReached:
            return "it takes too long or needs too much memory";
        case lil::OutcomeKind::Trapped:
            break;
        default:
            return outcome.message;
        }
        switch (outcome.reason)
        {
        case lil::TrapReason::Overflow:
            return "a calculation overflows";
        case lil::TrapReason::DivideByZero:
            return "it divides by zero";
        case lil::TrapReason::Conversion:
            return "a value does not fit into its new type";
        case lil::TrapReason::Bounds:
            return "it uses an element that does not exist";
        case lil::TrapReason::Null:
            return "it uses a null pointer";
        default:
            return "it stops with `@trap`";
        }
    }

    void report(Symbol global, std::string_view reason)
    {
        diagnostics.error(module.info(global).location,
                          std::format("the initial value of `{}` cannot be computed: {}",
                                      module.name(global), reason));
    }

    // Finds what has to be computed before the symbol, and the functions that this needs.
    bool visit(Symbol symbol)
    {
        State& state = states[symbol.index()];
        const Global* global = module.global(symbol);
        if (state != State::New)
        {
            if (state == State::Open && global != nullptr)
            {
                report(symbol, "it depends on itself");
                return false;
            }
            return true;
        }
        state = State::Open;
        const Body& body = global != nullptr ? global->body : module.function(symbol)->body;
        const bool isNeeded = global == nullptr || pending[symbol.index()];
        if (isNeeded && body.root.isValid())
        {
            if (!visitNodes(body, body.root))
            {
                return false;
            }
            (global != nullptr ? order : functions).push_back(symbol);
        }
        states[symbol.index()] = State::Done;
        return true;
    }

    bool visitNodes(const Body& body, Node node)
    {
        const NodeKind kind = body.kind(node);
        if ((kind == NodeKind::Global || kind == NodeKind::Function) && !visit(body.symbol(node)))
        {
            return false;
        }
        return std::ranges::all_of(body.children(node),
                                   [&](Node child) { return visitNodes(body, child); });
    }

    // Turns the addresses in the memory of the interpreter back into symbols.
    bool readBack(const ModuleLowering& lowering, lil::Interpreter& interpreter)
    {
        struct Target
        {
            std::variant<Symbol, Name> symbol;
            std::uint64_t address = 0;
        };

        HashMap<lil::Origin, Target> targets;
        const auto addTarget = [&](lil::Symbol symbol, std::variant<Symbol, Name> target)
        {
            const lil::Scalar address = interpreter.address(symbol).scalar();
            targets.insert(address.origin,
                           {.symbol = target, .address = address.bits.toUnsigned().value_or(0)});
        };
        for (std::size_t index = 0; index < module.symbolCount(); ++index)
        {
            const Global* global = module.global(Symbol(index));
            if (global == nullptr || !global->isThreadLocal)
            {
                addTarget(lowering.symbolOf(Symbol(index)), Symbol(index));
            }
        }
        lowering.forEachText([&](Name content, lil::Symbol symbol) { addTarget(symbol, content); });
        for (const Symbol global : order)
        {
            const lil::Memory::Snapshot snapshot = interpreter.memory().snapshot(
                interpreter.address(lowering.symbolOf(global)).scalar());
            InitialValue& value = values[global.index()];
            value = {.bytes = snapshot.bytes};
            for (const lil::Memory::StoredPointer& pointer : snapshot.pointers)
            {
                const Target* target = targets.find(pointer.origin);
                if (target == nullptr)
                {
                    report(global, "it holds a pointer to memory that only exists meanwhile");
                    return false;
                }
                std::ranges::fill_n(value.bytes.begin() +
                                        static_cast<std::ptrdiff_t>(pointer.offset),
                                    module.layout.pointerBits() / 8, std::uint8_t{0});
                value.addresses.push_back(
                    {.offset = pointer.offset,
                     .target = target->symbol,
                     .addend = static_cast<std::int64_t>(pointer.address - target->address)});
            }
        }
        return true;
    }

    const Module& module;
    std::vector<InitialValue>& values;
    const std::vector<bool>& pending;
    Diagnostics& diagnostics;
    std::vector<State> states;
    std::vector<Symbol> order;
    std::vector<Symbol> functions;
};

} // namespace

std::optional<std::vector<InitialValue>>
computeInitialValues(const Module& module, std::uint64_t stepLimit, Diagnostics& sink)
{
    std::vector<InitialValue> values(module.symbolCount());
    std::vector<bool> pending(module.symbolCount());
    Shapes shapes(module);
    bool needsCode = false;
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Global* global = module.global(Symbol(index));
        if (global == nullptr || !global->body.root.isValid())
        {
            continue;
        }
        if (!DirectWriter(module, shapes, values[index]).write(global->body, global->body.root, 0))
        {
            values[index] = {};
            pending[index] = true;
            needsCode = true;
        }
        std::ranges::sort(values[index].addresses, {}, &InitialAddress::offset);
    }
    if (needsCode && !Evaluator(module, values, pending, sink).run(stepLimit))
    {
        return std::nullopt;
    }
    return values;
}

} // namespace blitz::hil
