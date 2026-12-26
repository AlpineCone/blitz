#include "blitz/lil/verifier.hpp"

#include "blitz/lil/controlFlow.hpp"
#include "blitz/lil/text.hpp"
#include "lil/operandTypes.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace blitz::lil
{
namespace
{

// The conversions that need a rule for their operand.
bool isConversionValid(Opcode opcode, Type from, Type to, std::uint32_t pointerBits)
{
    if (opcode == Opcode::Bitcast)
    {
        return from.isValid() && !from.holdsPointers() && !to.holdsPointers() &&
               from.isScalable() == to.isScalable() &&
               std::uint64_t{from.laneCount()} * from.elementBits(pointerBits) ==
                   std::uint64_t{to.laneCount()} * to.elementBits(pointerBits);
    }
    if (from.withElement(Type::boolean()) != to.withElement(Type::boolean()))
    {
        return false; // The lanes differ.
    }
    switch (opcode)
    {
    case Opcode::Trunc:
        return from.holdsInts() && from.intWidth() > to.intWidth();
    case Opcode::SExt:
    case Opcode::ZExt:
        return from.holdsInts() && from.intWidth() < to.intWidth();
    case Opcode::FConvert:
        return from.holdsFloats() && from != to;
    case Opcode::IToFS:
    case Opcode::IToFU:
        return from.holdsInts();
    case Opcode::FToIS:
    case Opcode::FToIU:
    case Opcode::FToITrapS:
    case Opcode::FToITrapU:
        return from.holdsFloats();
    case Opcode::PtrAddr:
    case Opcode::PtrExpose:
        return from.holdsPointers() && to.intWidth() == pointerBits;
    default:
        return false;
    }
}

bool isFloatCombine(CombineKind kind)
{
    switch (kind)
    {
    case CombineKind::FAdd:
    case CombineKind::FSub:
    case CombineKind::FMul:
    case CombineKind::FMin:
    case CombineKind::FMax:
    case CombineKind::FMinNum:
    case CombineKind::FMaxNum:
        return true;
    default:
        return false;
    }
}

class FunctionVerifier
{
public:
    FunctionVerifier(const Function& target, Diagnostics& sink)
        : function(target), module(target.module()), diagnostics(sink)
    {}

    bool run()
    {
        checkSignature();
        if (function.isDeclaration() || !checkStructure())
        {
            return isValid;
        }
        // The remaining checks can rely on blocks that end properly and on existing symbols.
        for (const Block block : function.blocks())
        {
            for (const Instruction instruction : function.instructions(block))
            {
                checkInstruction(instruction);
            }
        }
        forEachFloating([&](Instruction instruction) { checkInstruction(instruction); });
        checkDominance();
        return isValid;
    }

private:
    void report(SourceLocation location, std::string message)
    {
        isValid = false;
        diagnostics.error(location, std::format("in `@{}`: {}", module.name(function.symbol()),
                                                std::move(message)));
    }

    // Reports a problem that makes the instruction too broken to print.
    void reportPlain(Instruction instruction, std::string_view message)
    {
        const InstructionInfo& info = function.info(instruction);
        report(function.location(instruction),
               std::format("`{}`: {}", operationName(info.opcode, info.detail), message));
    }

    void report(Instruction instruction, std::string_view message)
    {
        const Block block = function.block(instruction);
        const std::string place =
            block.isValid() ? std::format("block `{}`", blockName(function, block)) : "floating";
        report(function.location(instruction),
               std::format("{}: `{}`: {}", place, print(function, instruction), message));
    }

    void require(bool condition, Instruction instruction, std::string_view message)
    {
        if (!condition)
        {
            report(instruction, message);
        }
    }

    template <typename Visit>
    void forEachFloating(Visit&& visit)
    {
        for (std::size_t index = 0;
             function.hasFloating() && index < function.instructionCapacity(); ++index)
        {
            if (function.isFloating(Instruction(index)))
            {
                visit(Instruction(index));
            }
        }
    }

    void checkSignature()
    {
        const Signature& signature = function.signature();
        const SymbolInfo& info = module.info(function.symbol());
        if (signature.convention == CallingConvention::Auto &&
            (signature.isVariadic || info.linkage != Linkage::Internal || function.isDeclaration()))
        {
            report(SourceLocation{}, "only functions inside the module can use `conv(auto)`, and "
                                     "variadic ones cannot");
        }
        checkSignature(signature, SourceLocation{});
    }

    void checkSignature(const Signature& signature, SourceLocation location)
    {
        for (const Parameter& parameter : signature.parameters)
        {
            const bool isPointer = parameter.type.isPointer();
            if (!parameter.type.isValid() ||
                (parameter.extension != Extension::None && !parameter.type.isInt()) ||
                ((parameter.pass != PassKind::Direct || parameter.nonNull) && !isPointer) ||
                !std::has_single_bit(parameter.alignment))
            {
                report(location, std::format("a parameter of type `{}` has an attribute that does "
                                             "not fit",
                                             parameter.type.toString()));
            }
        }
        if (std::ranges::any_of(signature.results, [](Type type) { return !type.isValid(); }))
        {
            report(location, "a result has no type");
        }
    }

    // Checks what printing and the other checks need. Returns whether they can go on.
    bool checkStructure()
    {
        const std::span<const Value> parameters = function.parameters();
        const std::span<const Parameter> expected = function.signature().parameters;
        if (!std::ranges::equal(parameters, expected, [&](Value value, const Parameter& parameter)
        { return function.type(value) == parameter.type; }))
        {
            report(SourceLocation{},
                   "the first block does not have the parameters of the function");
        }
        for (const Block block : function.blocks())
        {
            if (!function.terminator(block).isValid())
            {
                report(SourceLocation{}, std::format("block `{}` does not end with `br`, `ret` or "
                                                     "another operation that leaves it",
                                                     blockName(function, block)));
                continue;
            }
            for (const Instruction instruction : function.instructions(block))
            {
                const bool isLast = !function.next(instruction).isValid();
                if (!isLast && operationInfo(function.opcode(instruction)).has(Trait::Terminator))
                {
                    reportPlain(instruction, "it must be the last operation of its block");
                }
                checkReferences(instruction);
            }
        }
        forEachFloating([&](Instruction instruction)
        {
            if (!operationInfo(function.opcode(instruction)).isPure())
            {
                reportPlain(instruction, "only pure operations can float");
            }
            checkReferences(instruction);
        });
        return isValid;
    }

    void checkReferences(Instruction instruction)
    {
        const InstructionInfo& info = function.info(instruction);
        const auto isSymbol = [&] { return info.immediate < module.symbolCount(); };
        if (isIndirectCall(info.opcode))
        {
            checkSignature(function.signature(info.signature()), function.location(instruction));
        }
        else if (isCall(info.opcode) && !(isSymbol() && module.function(info.symbol()) != nullptr))
        {
            reportPlain(instruction, "the callee is not a function of the module");
        }
        else if (info.opcode == Opcode::TlsAddr &&
                 !(isSymbol() && module.global(info.symbol()) != nullptr &&
                   module.global(info.symbol())->isThreadLocal))
        {
            reportPlain(instruction, "the operand must be a thread-local global");
        }
        for (const Value operand : function.operands(instruction))
        {
            if (!operand.isValid() || operand.index() >= function.valueCapacity())
            {
                reportPlain(instruction, "an operand is missing");
                return;
            }
            if (function.data(operand).kind == ValueKind::Result &&
                function.opcode(function.definition(operand)) == Opcode::Erased)
            {
                reportPlain(instruction, "an operand was erased");
                return;
            }
        }
        for (const BlockTarget& target : function.targets(instruction))
        {
            if (!target.block.isValid() || target.block.index() >= function.blockCapacity())
            {
                reportPlain(instruction, "a target is missing");
                return;
            }
        }
    }

    void checkInstruction(Instruction instruction)
    {
        const InstructionInfo& info = function.info(instruction);
        const OperationInfo& operation = operationInfo(info.opcode);
        const std::span<const Value> operands = function.operands(instruction);
        require(acceptsType(operation, info.type), instruction,
                "the operation does not work on this type");
        require(operation.flags.contains(info.flags), instruction,
                "the operation does not have this flag");
        const std::span<const std::string_view> details = detailNames(operation.detail);
        require(details.empty() || (info.detail < details.size() && !details[info.detail].empty()),
                instruction, "the operation has no such variant");
        if (!operation.has(Trait::Variable) && operands.size() != operation.operandCount())
        {
            report(instruction, std::format("expected {} operands", operation.operandCount()));
            return;
        }
        for (std::size_t index = 0; index < operands.size(); ++index)
        {
            const Type expected = expectedOperandType(function, instruction, index);
            const Type actual = function.type(operands[index]);
            if (expected.isValid() && actual != expected)
            {
                report(instruction, std::format("operand {} has type `{}`, expected `{}`",
                                                index + 1, actual.toString(), expected.toString()));
            }
            else if (!operation.has(Trait::Variable))
            {
                checkRule(instruction, operation.operands[index], actual, index);
            }
            checkAddress(instruction, operands[index]);
        }
        checkResults(instruction, operation);
        if (isCall(info.opcode))
        {
            checkCall(instruction, info);
        }
        checkTargets(instruction);
        checkSpecial(instruction, info);
    }

    // Checks the rules that allow more than one type.
    void checkRule(Instruction instruction, TypeRule rule, Type actual, std::size_t index)
    {
        const Type type = function.info(instruction).type;
        bool isRight = true;
        std::string_view wanted;
        if (rule == TypeRule::Pointer)
        {
            isRight = actual.isPointer();
            wanted = "a pointer";
        }
        else if (rule == TypeRule::Pointers)
        {
            isRight = actual.holdsPointers() && actual == type.withElement(actual.element());
            wanted = "one pointer for each lane";
        }
        else if (rule == TypeRule::Condition)
        {
            isRight =
                actual.isBool() || (type.isVector() && actual == type.withElement(Type::boolean()));
            wanted = "`i1`, or one `i1` for each lane";
        }
        if (!isRight)
        {
            report(instruction, std::format("operand {} has type `{}`, expected {}", index + 1,
                                            actual.toString(), wanted));
        }
    }

    // An address constant must make sense wherever it is used.
    void checkAddress(Instruction instruction, Value operand)
    {
        const ValueData& data = function.data(operand);
        if (data.kind == ValueKind::Splat)
        {
            checkAddress(instruction, Value(data.owner));
        }
        else if (data.kind == ValueKind::Vector)
        {
            for (const Value lane : function.constantLanes(operand))
            {
                checkAddress(instruction, lane);
            }
        }
        else if (data.kind == ValueKind::Address)
        {
            const Symbol symbol(data.owner);
            const Function* target = module.function(symbol);
            require(target == nullptr || target->signature().convention != CallingConvention::Auto,
                    instruction,
                    "a function whose address is taken cannot use `conv(auto)`; give it `conv(c)`");
            require(target != nullptr || !module.global(symbol)->isThreadLocal, instruction,
                    "the address of a thread-local global comes from `tls.addr`");
        }
    }

    void checkResults(Instruction instruction, const OperationInfo& operation)
    {
        const ValueRange results = function.results(instruction);
        const Opcode opcode = operation.opcode;
        if (opcode == Opcode::Call || opcode == Opcode::CallIndirect)
        {
            const std::span<const Type> expected = function.calleeSignature(instruction).results;
            require(std::ranges::equal(results, expected, {},
                                       [&](Value value) { return function.type(value); }),
                    instruction, "the results do not match the signature of the callee");
        }
        else
        {
            require(results.size() == operation.resultCount(), instruction,
                    "the operation has the wrong number of results");
        }
    }

    void checkCall(Instruction instruction, const InstructionInfo& info)
    {
        const Signature& signature = function.calleeSignature(instruction);
        std::size_t arguments = function.operands(instruction).size();
        for (const BlockTarget& target : function.targets(instruction))
        {
            arguments -= target.argumentCount;
        }
        if (isIndirectCall(info.opcode))
        {
            if (arguments == 0)
            {
                report(instruction, "the pointer to call is missing");
                return;
            }
            require(function.type(function.operands(instruction)[0]) == Type::pointer(),
                    instruction, "the callee must have type `ptr`");
            require(signature.convention != CallingConvention::Auto, instruction,
                    "`conv(auto)` works only for direct calls");
            --arguments;
        }
        const std::size_t wanted = signature.parameters.size();
        if (signature.isVariadic ? arguments < wanted : arguments != wanted)
        {
            report(instruction,
                   std::format("got {} arguments, but the callee takes {}{}", arguments, wanted,
                               signature.isVariadic ? " or more" : ""));
        }
        if (info.opcode == Opcode::TailCall || info.opcode == Opcode::TailCallIndirect)
        {
            const Signature& own = function.signature();
            require(signature.results == own.results && signature.convention == own.convention &&
                        !signature.isVariadic && !own.isVariadic,
                    instruction,
                    "a tail call needs a callee with the same results and convention, "
                    "and without variable arguments");
            require(!own.neverReturns || signature.neverReturns, instruction,
                    "a `noreturn` function can only tail call another one");
            require(!own.neverUnwinds || signature.neverUnwinds, instruction,
                    "a `nounwind` function can only tail call another one");
        }
    }

    void checkTargets(Instruction instruction)
    {
        const std::span<const BlockTarget> targets = function.targets(instruction);
        for (std::size_t index = 0; index < targets.size(); ++index)
        {
            const BlockTarget& target = targets[index];
            const std::size_t implicit = implicitArgumentCount(function, instruction, index);
            const std::span<const Value> parameters = function.parameters(target.block);
            require(target.block != function.entry(), instruction,
                    "the first block cannot be a target");
            if (parameters.size() != implicit + target.argumentCount)
            {
                report(instruction,
                       std::format("block `{}` takes {} arguments, but gets {}",
                                   blockName(function, target.block), parameters.size(),
                                   implicit + target.argumentCount));
                continue;
            }
            for (std::size_t position = 0; position < implicit; ++position)
            {
                const Type given = index == 0
                                       ? function.calleeSignature(instruction).results[position]
                                       : Type::pointer();
                if (function.type(parameters[position]) != given)
                {
                    report(instruction, std::format("parameter {} of block `{}` must have type "
                                                    "`{}`",
                                                    position + 1, blockName(function, target.block),
                                                    given.toString()));
                }
            }
        }
    }

    void checkSpecial(Instruction instruction, const InstructionInfo& info)
    {
        const std::span<const Value> operands = function.operands(instruction);
        const std::span<const BlockTarget> targets = function.targets(instruction);
        switch (info.opcode)
        {
        case Opcode::Trunc:
        case Opcode::SExt:
        case Opcode::ZExt:
        case Opcode::FConvert:
        case Opcode::IToFS:
        case Opcode::IToFU:
        case Opcode::FToIS:
        case Opcode::FToIU:
        case Opcode::FToITrapS:
        case Opcode::FToITrapU:
        case Opcode::Bitcast:
        case Opcode::PtrAddr:
        case Opcode::PtrExpose:
            if (const Type from = function.type(operands[0]);
                !isConversionValid(info.opcode, from, info.type, function.pointerBits()))
            {
                report(instruction, std::format("`{}` cannot become `{}` this way", from.toString(),
                                                info.type.toString()));
            }
            break;
        case Opcode::ByteSwap:
            require(info.type.intWidth() % 8 == 0, instruction,
                    "the width must be a multiple of 8");
            break;
        case Opcode::Shuffle:
            checkShuffle(instruction, info.type);
            break;
        case Opcode::Reduce:
            require(isFloatCombine(info.detailAs<CombineKind>()) ? info.type.holdsFloats()
                                                                 : info.type.holdsInts(),
                    instruction, "the operation does not work on this type");
            require(info.flags.empty() || info.type.holdsFloats(), instruction,
                    "only float reductions have flags");
            break;
        case Opcode::FClass:
            require(info.immediate != 0 && info.immediate >> FloatClassCount == 0, instruction,
                    "at least one class must be listed");
            break;
        case Opcode::StackRestore:
        case Opcode::LifetimeStart:
        case Opcode::LifetimeEnd:
            require(info.opcode == Opcode::StackRestore ||
                        function.data(operands[0]).kind == ValueKind::Slot,
                    instruction, "the operand must be a stack slot");
            break;
        case Opcode::AtomicLoad:
        case Opcode::AtomicStore:
        case Opcode::AtomicRmw:
        case Opcode::AtomicCas:
        case Opcode::Fence:
            checkAtomic(instruction, info);
            break;
        case Opcode::LoadMasked:
        case Opcode::StoreMasked:
        case Opcode::LoadGather:
        case Opcode::StoreScatter:
            require(info.type.elementBits(function.pointerBits()) % 8 == 0, instruction,
                    "each lane must take whole bytes");
            break;
        case Opcode::Jump:
            require(targets.size() == 1, instruction, "expected one target");
            break;
        case Opcode::Branch:
        case Opcode::Invoke:
        case Opcode::InvokeIndirect:
            require(targets.size() == 2, instruction, "expected two targets");
            break;
        case Opcode::Switch:
            checkSwitch(instruction, info.type);
            break;
        case Opcode::Return:
            require(operands.size() == function.signature().results.size(), instruction,
                    "the values do not match the results of the function");
            require(!function.signature().neverReturns, instruction,
                    "a `noreturn` function cannot return");
            break;
        default:
            break;
        }
    }

    void checkShuffle(Instruction instruction, Type type)
    {
        const Type source = function.type(function.operands(instruction)[0]);
        const std::span<const std::uint32_t> lanes = function.shuffleLanes(instruction);
        require(source == function.type(function.operands(instruction)[1]) && source.isVector() &&
                    source.element() == type.element(),
                instruction, "both vectors must have the same type, with lanes like the result");
        require(!source.isScalable() && !type.isScalable(), instruction,
                "scalable vectors cannot be shuffled");
        require(lanes.size() == type.laneCount() &&
                    std::ranges::all_of(lanes, [&](std::uint32_t lane)
        { return lane == PoisonLane || lane / 2 < source.laneCount(); }),
                instruction, "the list needs one lane number of the two vectors for each result");
    }

    void checkAtomic(Instruction instruction, const InstructionInfo& info)
    {
        if (info.opcode == Opcode::Fence)
        {
            require(info.ordering != Ordering::Relaxed, instruction,
                    "a relaxed fence has no effect");
            return;
        }
        const std::uint64_t size = accessSize(info.type, module.layout());
        require(std::has_single_bit(size) && size <= 16, instruction,
                "atomic accesses need a size of 1, 2, 4, 8 or 16 bytes");
        const auto releases = [](Ordering ordering)
        { return ordering == Ordering::Release || ordering == Ordering::AcquireRelease; };
        const auto acquires = [](Ordering ordering)
        { return ordering == Ordering::Acquire || ordering == Ordering::AcquireRelease; };
        if (info.opcode == Opcode::AtomicLoad)
        {
            require(!releases(info.ordering), instruction, "a load cannot release");
        }
        else if (info.opcode == Opcode::AtomicStore)
        {
            require(!acquires(info.ordering), instruction, "a store cannot acquire");
        }
        else if (info.opcode == Opcode::AtomicCas)
        {
            require(!releases(info.failureOrdering), instruction,
                    "the failure case only loads, so it cannot release");
            require(!info.type.isFloat(), instruction,
                    "comparing bits needs an integer or pointer type");
        }
        else
        {
            const auto kind = info.detailAs<CombineKind>();
            require(kind == CombineKind::Exchange ||
                        (isFloatCombine(kind) ? info.type.isFloat() : info.type.isInt()),
                    instruction, "the operation does not work on this type");
        }
    }

    void checkSwitch(Instruction instruction, Type type)
    {
        const std::span<const BlockTarget> targets = function.targets(instruction);
        require(!targets.empty(), instruction, "the target for all other values is missing");
        HashMap<Value, bool> seen;
        for (std::size_t index = 1; index < targets.size(); ++index)
        {
            const Value value = targets[index].caseValue;
            require(value.isValid() && function.type(value) == type &&
                        function.data(value).kind == ValueKind::Bits,
                    instruction, "a case needs an integer constant of the right type");
            if (value.isValid() && !seen.insert(value, true).inserted)
            {
                report(instruction, "two cases have the same value");
                return;
            }
        }
    }

    // Dominance. A floating operation is available from the deepest block that defines one of
    // its operands.

    void checkDominance()
    {
        const ControlFlow flow(function);
        SmallVector<std::uint32_t, 0> positions; // Of ordered instructions in their blocks.
        positions.resize(function.instructionCapacity());
        for (const Block block : function.blocks())
        {
            std::uint32_t position = 0;
            for (const Instruction instruction : function.instructions(block))
            {
                positions[instruction.index()] = ++position;
            }
        }
        if (!findFloatingPlaces(flow, positions))
        {
            return;
        }
        for (const Block block : flow.reversePostorder())
        {
            for (const Instruction instruction : function.instructions(block))
            {
                const Place place{.block = block, .position = positions[instruction.index()]};
                for (const Value operand : function.operands(instruction))
                {
                    if (!isBefore(flow, placeOf(operand, positions), place))
                    {
                        report(instruction, std::format("operand `{}` is not defined on every "
                                                        "path to this instruction",
                                                        nameOf(operand)));
                    }
                }
            }
        }
    }

    // Where a value becomes available. Position zero is the start of the block.
    struct Place
    {
        Block block;
        std::uint32_t position = 0;
    };

    [[nodiscard]] Place placeOf(Value value, std::span<const std::uint32_t> positions) const
    {
        const ValueData& data = function.data(value);
        if (data.kind == ValueKind::Parameter)
        {
            return {.block = Block(data.owner)};
        }
        if (data.kind == ValueKind::Result)
        {
            const Instruction definition(data.owner);
            return function.isFloating(definition)
                       ? places[definition.index()]
                       : Place{.block = function.block(definition),
                               .position = positions[definition.index()]};
        }
        return {.block = function.entry()};
    }

    static bool isBefore(const ControlFlow& flow, const Place& left, const Place& right)
    {
        if (left.block == right.block)
        {
            return left.position < right.position;
        }
        return flow.isReachable(left.block) && flow.dominates(left.block, right.block);
    }

    [[nodiscard]] std::string nameOf(Value value) const
    {
        const std::string_view name = function.name(value);
        return name.empty()
                   ? std::format("%{} of type {}", value.index(), function.type(value).toString())
                   : std::format("%{}", name);
    }

    bool findFloatingPlaces(const ControlFlow& flow, std::span<const std::uint32_t> positions)
    {
        enum class State : std::uint8_t
        {
            New,
            Open,
            Done
        };
        places.resize(function.instructionCapacity());
        SmallVector<State, 0> states;
        states.resize(function.instructionCapacity());
        bool isOrdered = true;
        SmallVector<Instruction, 32> stack;
        forEachFloating([&](Instruction root)
        {
            stack.push(root);
            while (!stack.empty() && isOrdered)
            {
                const Instruction instruction = stack.back();
                State& state = states[instruction.index()];
                if (state == State::Done)
                {
                    stack.pop();
                    continue;
                }
                const bool isFirstVisit = std::exchange(state, State::Open) == State::New;
                const std::size_t before = stack.size();
                for (const Value operand : function.operands(instruction))
                {
                    if (function.data(operand).kind != ValueKind::Result ||
                        !function.isFloating(function.definition(operand)))
                    {
                        continue;
                    }
                    const Instruction definition = function.definition(operand);
                    const State other = states[definition.index()];
                    if (other == State::Open || (other == State::New && !isFirstVisit))
                    {
                        report(instruction, "the operation depends on itself");
                        isOrdered = false;
                        return;
                    }
                    if (other == State::New)
                    {
                        stack.push(definition);
                    }
                }
                if (stack.size() == before)
                {
                    states[instruction.index()] = State::Done;
                    places[instruction.index()] = latestPlace(flow, instruction, positions);
                    stack.pop();
                }
            }
        });
        return isOrdered;
    }

    Place latestPlace(const ControlFlow& flow, Instruction instruction,
                      std::span<const std::uint32_t> positions)
    {
        Place latest{.block = function.entry()};
        for (const Value operand : function.operands(instruction))
        {
            const Place place = placeOf(operand, positions);
            if (!flow.isReachable(place.block) || !flow.isReachable(latest.block))
            {
                // Code that never runs has no dominators.
                latest = flow.isReachable(latest.block) ? place : latest;
            }
            else if (place.block == latest.block)
            {
                latest.position = std::max(latest.position, place.position);
            }
            else if (flow.dominates(latest.block, place.block))
            {
                latest = place;
            }
            else if (!flow.dominates(place.block, latest.block))
            {
                report(instruction, "no block sees all operands");
            }
        }
        return latest;
    }

    const Function& function;
    const Module& module;
    Diagnostics& diagnostics;
    SmallVector<Place, 0> places; // Of floating operations.
    bool isValid = true;
};

} // namespace

bool verify(const Function& function, Diagnostics& diagnostics)
{
    return FunctionVerifier(function, diagnostics).run();
}

bool verify(const Module& module, Diagnostics& diagnostics)
{
    bool isValid = true;
    const auto report = [&](Symbol symbol, std::string_view message)
    {
        isValid = false;
        diagnostics.error({}, std::format("`@{}`: {}", module.name(symbol), message));
    };
    const std::uint64_t pointerSize = module.layout().pointer().size;
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Symbol symbol(index);
        const SymbolInfo& info = module.info(symbol);
        if (module.isDeclaration(symbol) && info.linkage != Linkage::Export &&
            info.linkage != Linkage::Weak)
        {
            report(symbol, "a declaration must be `extern` or `weak extern`");
        }
        if (info.linkage == Linkage::Internal && info.visibility != Visibility::Default)
        {
            report(symbol, "`hidden` and `protected` need a symbol that the linker can see");
        }
        if (info.alignment != 0 && !std::has_single_bit(info.alignment))
        {
            report(symbol, "the alignment must be a power of two");
        }
        if (const Function* function = module.function(symbol))
        {
            isValid &= verify(*function, diagnostics);
            continue;
        }
        const Global& global = *module.global(symbol);
        if (global.isDeclaration && global.size() != 0)
        {
            report(symbol, "a declaration has no content");
        }
        if (global.zeroTail > module.layout().largestObjectSize() - global.bytes.size())
        {
            report(symbol, "the global is too large");
        }
        std::uint64_t end = 0;
        for (const AddressItem& item : global.addresses)
        {
            if (item.offset < end || item.offset + pointerSize > global.bytes.size())
            {
                report(symbol, "the addresses in the content overlap or are out of order");
                break;
            }
            end = item.offset + pointerSize;
            const Function* target = module.function(item.symbol);
            if (target != nullptr ? target->signature().convention == CallingConvention::Auto
                                  : module.global(item.symbol)->isThreadLocal)
            {
                report(symbol, std::format("the content cannot hold the address of `@{}`: it is "
                                           "thread-local or uses `conv(auto)`",
                                           module.name(item.symbol)));
            }
        }
    }
    return isValid;
}

} // namespace blitz::lil
