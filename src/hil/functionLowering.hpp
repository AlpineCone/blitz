#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/builder.hpp"
#include "hil/callInterface.hpp"
#include "hil/moduleLowering.hpp"
#include "hil/shapes.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace blitz::hil
{

using Leaves = SmallVector<lil::Value, 4>;

// Something that can be read or written.
struct Place
{
    enum class Kind : std::uint8_t
    {
        Variables, // Leaves that exist as LIL values.
        Memory,
        Bits // Memory at any bit, in a packed struct.
    };

    Kind kind = Kind::Memory;
    std::uint32_t firstVariable = 0;
    lil::Value address = {};
    std::uint64_t alignment = 1;
    std::uint32_t bit = 0;     // Counted from the address.
    lil::Value lane = {};      // For one element of a vector.
    lil::Type vectorType = {}; // The vector that the element belongs to.
};

// Translates the body of one function. HIL is structured, so the LIL values of all variables
// are known at every point, and block parameters are made where ways through the code meet.
class FunctionLowering
{
public:
    FunctionLowering(ModuleLowering& owner, const Body& source, lil::Function& target);

    void lowerFunction(Type type, const CallInterface& plan);
    // Stores the value of the body in memory.
    void lowerInitializer(Type type, lil::Value address);

private:
    // Ways through the code that meet at one point. The jumps are only written when all of them
    // are known, because the block needs a parameter for each variable that differs.
    struct Change
    {
        std::uint32_t variable;
        lil::Value value;
    };

    struct Edge
    {
        std::uint32_t exit; // Position in `exits`.
        std::uint32_t target;
        SmallVector<Change, 4> changes = {};
    };

    struct Join
    {
        std::size_t logStart = 0;
        std::uint32_t variableLimit = 0; // Later variables do not exist where the ways meet.
        SmallVector<Edge, 2> edges = {};
    };

    struct ExitTarget
    {
        lil::Block block = {};
        lil::Value caseValue = {};
        SmallVector<lil::Value, 4> arguments = {};
    };

    // The end of a block that waits for its targets.
    struct Exit
    {
        lil::Block block;
        lil::Value condition; // Invalid for a jump.
        bool isSwitch = false;
        std::uint32_t openTargets = 0;
        SmallVector<ExitTarget, 2> targets = {};
    };

    struct LoopState
    {
        Join* atBreak = nullptr;
        Join* atContinue = nullptr;
        std::size_t deferCount = 0;
    };

    struct LoopHeader
    {
        lil::Block block;
        SmallVector<std::uint32_t, 8> variables;
    };

    struct LocalState
    {
        std::uint32_t firstVariable = 0;
        bool isDeclared = false;
        bool isReserved = false; // The variables exist from the start of the function.
        Place slot = {};         // Has an address once the variable is declared.
    };

    // How arithmetic behaves at this point.
    struct Rules
    {
        RuleKind arithmetic = RuleKind::Unchecked; // Stands for wrapping.
        bool dropsBounds = false;
        std::uint32_t overflowVariable = 0;
    };

    // Variables and control flow, in flowLowering.cpp

    void scan(Node node);
    [[nodiscard]] bool isInMemory(Local local);
    std::uint32_t addVariables(std::size_t count);
    void setVariable(std::uint32_t variable, lil::Value value);
    void undo(std::size_t mark);
    [[nodiscard]] Join makeJoin() const;
    std::uint32_t addExit(lil::Value condition, std::size_t targetCount);
    void addEdge(Join& join, std::uint32_t exit, std::size_t target);
    void jumpTo(Join& join);
    void branchTo(lil::Value condition, Join& whenTrue, Join& whenFalse);
    void bind(Join& join);
    void mergeEdges(Join& join);
    void finishExit(Exit& exit);
    void setUnreachable();
    // `counter` is a variable that the loop itself changes.
    LoopHeader openLoop(Loop loop, std::span<const std::uint32_t> counters = {});
    void repeatLoop(const LoopHeader& header);
    void trapUnless(lil::Value condition, lil::TrapReason reason);
    void lowerCondition(Node node, Join& whenTrue, Join& whenFalse);
    void runDefers(std::size_t mark);
    void finish();

    // Statements, in statementLowering.cpp

    void lowerStatement(Node node);
    void lowerScope(Node node); // Runs the defers of the statement at its end.
    void lowerDeclare(Node node);
    void lowerUnpack(Node node);
    void lowerAssign(Node node);
    void lowerUpdate(Node node);
    void lowerIf(Node node);
    void lowerLoop(Node node);
    void lowerForEach(Node node);
    void lowerForRange(Node node);
    void lowerSwitch(Node node);
    void lowerSelector(Node node, std::span<Join> cases, Join& other);
    void lowerReturn(Node node);
    // The value is in `leaves`, or already where the result belongs.
    void finishReturn(const Leaves& leaves);
    void returnError(lil::Value code);
    void declareLocal(Local local);
    void setLocal(Local local, const Leaves& leaves);
    // Runs `lowerArm` for the case of a match that fits.
    template <typename LowerArm>
    void lowerMatch(Node node, const LowerArm& lowerArm);
    void bindParts(Type variant, std::uint64_t position, const Place& from,
                   std::span<const Node> parts);

    // Values, in valueLowering.cpp

    Leaves lowerValue(Node node);

    lil::Value lowerScalar(Node node) { return lowerValue(node)[0]; }

    Leaves lowerBinary(Node node);
    lil::Value lowerArithmetic(BinaryOperator operation, Type type, lil::Value left,
                               lil::Value right, SourceLocation place);
    lil::Value lowerInteger(BinaryOperator operation, Type type, lil::Value left, lil::Value right,
                            SourceLocation place);
    lil::Value lowerShiftAmount(Type valueType, Type amountType, lil::Value amount);
    lil::Value movePointer(Type pointer, lil::Value value, Type indexType, lil::Value index,
                           bool isNegative);
    lil::Value lowerCompare(Node node);
    Leaves lowerConvert(Node node);
    lil::Value lowerCast(Type from, Type to, lil::Value value);
    lil::Value castInteger(Type from, Type to, lil::Value value);
    lil::Value castToEnum(Type to, lil::Value value);
    Leaves lowerBuiltin(Node node);
    Leaves lowerAtomic(Node node);
    Leaves lowerCatch(Node node);
    Leaves lowerTry(Node node);
    Leaves lowerRule(Node node);
    Leaves lowerSlice(Node node);
    Leaves lowerFlag(Node node); // `&&`, `||` and `is` as values.
    // Runs `store` with each value that the node may have.
    template <typename Store>
    void lowerChoices(Node node, const Store& store);
    // Whether an error result holds an error. Leaves its value in `value` or `memory`.
    lil::Value lowerErrorCode(Node node, Leaves& value, Place& memory);
    lil::Value lowerIndex(Node node, lil::Value count, bool allowsEnd = false);
    [[nodiscard]] Leaves poison(Type type);
    [[nodiscard]] Leaves zero(Type type);
    [[nodiscard]] lil::Value word(std::uint64_t value);

    // Memory, in memoryLowering.cpp

    Place lowerPlace(Node node);
    Place variablePlace(Local local);
    Place partPlace(const Place& base, Type composite, std::size_t position);
    Place elementPlace(Node node);
    [[nodiscard]] bool hasPlace(Node node) const;
    // Memory that holds the value of the node. It may be the variable itself.
    Place lowerToMemory(Node node);
    // Stores the value where nothing refers to yet.
    void lowerInto(Node node, const Place& place);
    void lowerMake(Node node, const Place& place);
    Leaves loadPlace(const Place& place, Type type);
    void storePlace(const Place& place, Type type, const Leaves& leaves);
    lil::Value loadBits(const Place& place, lil::Type type);
    void storeBits(const Place& place, lil::Type type, lil::Value value);
    void copy(const Place& to, const Place& from, Type type, bool mayOverlap);
    void clear(const Place& to, Type type);
    Place temporary(Type type, std::uint64_t smallestSize = 0);
    lil::Value moveAddress(lil::Value address, std::uint64_t offset);

    // Calls, in callLowering.cpp

    // Memory results go to `target`, or to new memory without one.
    Leaves lowerCall(Node node, const Place* target);
    void passArgument(Node node, const PassPlan& plan, SmallVector<lil::Value, 8>& arguments);
    void passPieces(const Place& from, const PassPlan& plan, SmallVector<lil::Value, 8>& arguments);

    [[nodiscard]] const Shape& shapeOf(Type type) { return owner.shapes.of(type); }

    [[nodiscard]] Type typeOf(Node node) const { return body.type(node); }

    [[nodiscard]] bool isSigned(Type type) const;

    ModuleLowering& owner;
    const Module& module;
    const TypeTable& types;
    const Body& body;
    lil::Function& function;
    lil::Builder builder;

    CallInterface interfacePlan;
    Type resultType;
    Place resultPlace; // Where a result in memory goes.

    bool isReachable = true;
    lil::Block deadBlock; // Takes what follows code that never ends. Removed at the end.
    std::vector<lil::Value> variables;
    std::vector<Change> log; // Old values, for going back to an earlier point.
    std::vector<Exit> exits;
    std::vector<std::uint32_t> freeExits;
    std::vector<LocalState> locals;
    std::vector<LoopState> loops;
    std::vector<Node> defers;
    Join* nextCase = nullptr; // Where `fallthrough` goes.
    std::size_t caseDefers = 0;
    Rules rules;
    SmallVector<lil::Block, 8> trapBlocks;

    // For each loop, the variables that it assigns, as a range of `assignments`.
    struct Range
    {
        std::size_t first = 0;
        std::size_t last = 0;
    };

    std::vector<Range> loopAssignments;
    std::vector<Local> assignments;
    // Marks variables that were seen, for merging without clearing anything.
    std::vector<std::uint32_t> seen;
    std::uint32_t seenMark = 0;
    std::vector<std::uint32_t> positions;
};

} // namespace blitz::hil
