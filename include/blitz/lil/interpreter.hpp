#pragma once

#include "blitz/lil/evaluate.hpp"
#include "blitz/lil/memory.hpp"
#include "blitz/lil/module.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::lil
{

struct InterpreterOptions
{
    std::uint64_t stepLimit = 1'000'000'000; // Instructions to run before giving up.
    std::uint64_t memoryLimit = std::uint64_t{1} << 30;
    std::uint32_t callDepthLimit = 10'000;
    std::uint32_t vectorScale = 2; // The `n` of scalable vectors.
};

enum class OutcomeKind : std::uint8_t
{
    Returned,
    Unwound,   // An exception left the first function.
    Trapped,   // The program stopped itself.
    Undefined, // The program broke a rule of the undefined behavior list.
    LimitReached,
    Unsupported // The program needs something that only a real system has.
};

struct Outcome
{
    OutcomeKind kind = OutcomeKind::Returned;
    SmallVector<RuntimeValue, 2> values = {}; // The results, or the exception.
    TrapReason reason = TrapReason::Explicit; // When it trapped.
    std::string message = {};                 // What happened and where, unless it returned.
};

// What a function of the host program gives back.
struct HostResult
{
    SmallVector<RuntimeValue, 2> values = {};
    std::optional<RuntimeValue> exception = {}; // Unwinds the caller.
    std::optional<TrapReason> trap = {};
    std::optional<std::string> undefined = {}; // The caller broke a rule of the function.
};

// Runs LIL exactly as docs/lil.md defines it, and reports every use of undefined behavior.
// It favors clear results over speed. The module must be valid and must not change meanwhile.
class Interpreter
{
public:
    using HostFunction =
        std::function<HostResult(Interpreter&, std::span<const RuntimeValue> arguments)>;

    explicit Interpreter(const Module& program, const InterpreterOptions& limits = {});
    ~Interpreter();

    Interpreter(const Interpreter&) = delete;
    Interpreter& operator=(const Interpreter&) = delete;

    // Defines an `extern` function.
    void provide(std::string_view name, HostFunction function);

    // Runs a function until it ends. Memory keeps its content for the next call.
    Outcome call(Symbol symbol, std::span<const RuntimeValue> arguments);

    [[nodiscard]] Memory& memory() { return ownMemory; }

    // The address of a function or global.
    [[nodiscard]] RuntimeValue address(Symbol symbol) const;

    [[nodiscard]] std::uint64_t stepsUsed() const { return steps; }

private:
    struct Prepared;
    struct Frame;

    // What a step means for the loop that runs instructions.
    enum class Progress : std::uint8_t
    {
        Continue,
        Finished // `outcome` holds the result.
    };

    void initializeGlobals();
    const Prepared* prepare(Symbol symbol);
    RuntimeValue constantValue(const Function& function, Value value) const;

    Progress step();
    Progress execute(Instruction instruction);
    Progress executeMemory(Instruction instruction);
    Progress executeMasked(Instruction instruction);
    Progress executeAtomic(Instruction instruction);
    Progress executeStack(Instruction instruction);
    Progress executeCall(Instruction instruction);
    Progress executePure(Instruction instruction);

    Progress enter(Symbol symbol, std::span<const RuntimeValue> arguments, bool replacesFrame);
    Progress callHost(const Function& function, std::span<const RuntimeValue> arguments,
                      bool replacesFrame);
    Progress leave(SmallVector<RuntimeValue, 2> values);
    Progress finishCall(SmallVector<RuntimeValue, 2> values);
    Progress unwind(RuntimeValue exception);
    Progress unwindCaller(RuntimeValue exception);
    Progress jump(Instruction instruction, std::size_t target,
                  std::span<const RuntimeValue> provided = {});
    void releaseFrame();

    [[nodiscard]] const RuntimeValue& operand(Value value) const;
    [[nodiscard]] const RuntimeValue& operand(Instruction instruction, std::size_t index) const;
    Progress setResult(Instruction instruction, Result<RuntimeValue> value);
    Progress finish(const Result<void>& result);

    Progress undefined(std::string_view message);
    Progress trap(TrapReason reason);
    Progress stop(OutcomeKind kind, std::string_view message);
    [[nodiscard]] std::string place() const;

    const Module& module;
    InterpreterOptions options;
    Memory ownMemory;
    std::uint64_t steps = 0;
    std::vector<Scalar> addresses; // Of all symbols.
    HashMap<std::uint64_t, Symbol> functionsByAddress;
    std::vector<std::unique_ptr<Prepared>> prepared; // Indexed by symbol. Made on first use.
    std::vector<HostFunction> hostFunctions;         // Indexed by symbol.
    std::vector<Frame> frames;
    Outcome outcome;
    std::optional<std::string> setupError;
};

} // namespace blitz::lil
