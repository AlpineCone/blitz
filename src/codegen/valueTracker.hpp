#pragma once

#include "codegen/frameLayout.hpp"
#include "codegen/livePlan.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace blitz::codegen
{

// Where a value can live.
enum class Storage : std::uint8_t
{
    General, // A general register, or a slot in the stack frame.
    Float,   // A floating-point register, or a slot.
    Memory   // Always a slot.
};

struct StorageInfo
{
    Storage storage = Storage::General;
    std::uint32_t size = 8; // The bytes that a slot needs.

    [[nodiscard]] std::uint32_t alignment() const { return size >= 16 ? 16 : 8; }
};

// Remembers where every value is while code for a function is written in one pass. Values
// move between registers and their slot on demand.
//
// All values that a later block needs are in their slots when a block ends, so every way into
// a block finds them there. A value is written to its slot at most once.
//
// `Machine` describes the registers and writes the instructions that move values:
//     using Register = ...;                                  // An enum from 0, with `None`.
//     static constexpr unsigned registerCount;
//     static std::uint32_t allocatable(Storage);             // As a set of bits.
//     static constexpr std::uint32_t preserved;              // Registers that calls keep.
//     void store(std::int32_t slot, Register from, const StorageInfo&);
//     void load(Register to, std::int32_t slot, const StorageInfo&);
//     void copy(Register to, Register from, const StorageInfo&);
template <typename Machine>
class ValueTracker
{
public:
    using Register = typename Machine::Register;
    using Value = lil::Value;

    explicit ValueTracker(Machine& writer) : machine(writer) {}

    void begin(const LivePlan& lifetimes, std::size_t valueCount, std::uint64_t reservedFrame)
    {
        plan = &lifetimes;
        states.clear();
        states.resize(valueCount);
        expiring.clear();
        expiring.resize(lifetimes.order().size());
        occupants.fill(Value());
        dying.clear();
        occupied = 0;
        pinned = 0;
        everUsed = 0;
        position = 0;
        instruction = 0;
        frame.clear(reservedFrame);
    }

    FrameLayout frame;

    // The registers that held something at any time.
    [[nodiscard]] std::uint32_t usedRegisters() const { return everUsed; }

    // Definitions

    // The register holds the new value from now on. It must be pinned, or free.
    void define(Value value, Register reg, const StorageInfo& info)
    {
        State& state = start(value, info);
        if (state.uses != 0 || isNeededLater(value))
        {
            occupy(reg, value);
            state.reg = reg;
        }
    }

    // Gives the value a slot, whose content the caller writes. Does nothing if it has one.
    std::int32_t defineInSlot(Value value, const StorageInfo& info)
    {
        State& state = states[value.index()];
        if (state.slot != 0)
        {
            return state.slot;
        }
        start(value, info);
        state.slot = frame.allocate(info.size, info.alignment());
        state.ownsSlot = true;
        state.isInSlot = true;
        if (isDying(value))
        {
            dying.push(value);
        }
        return state.slot;
    }

    // The value is in memory that belongs to somebody else, such as the caller.
    void defineAt(Value value, std::int32_t slot, const StorageInfo& info)
    {
        State& state = start(value, info);
        state.slot = slot;
        state.isInSlot = true;
    }

    // Uses

    // Counts the operands as used. They stay available until `finishInstruction`.
    void consume(std::span<const Value> operands)
    {
        for (const Value value : operands)
        {
            State& state = states[value.index()];
            if (!state.isTracked)
            {
                continue;
            }
            state.isRepeated = state.lastInstruction == instruction;
            state.lastInstruction = instruction;
            --state.uses;
            if (isDying(value))
            {
                dying.push(value);
            }
        }
    }

    // Whether nothing needs the value after the current instruction.
    [[nodiscard]] bool isDying(Value value) const
    {
        return states[value.index()].uses == 0 && !isNeededLater(value);
    }

    [[nodiscard]] const StorageInfo& storage(Value value) const
    {
        return states[value.index()].info;
    }

    // The register that holds the value, if any.
    [[nodiscard]] Register registerOf(Value value) const { return states[value.index()].reg; }

    [[nodiscard]] bool isInSlot(Value value) const { return states[value.index()].isInSlot; }

    // The value must have a slot.
    [[nodiscard]] std::int32_t slotOf(Value value) const
    {
        check(states[value.index()].slot != 0, "the value has no slot");
        return states[value.index()].slot;
    }

    // Brings the value into a register and pins it.
    Register load(Value value)
    {
        State& state = states[value.index()];
        check(state.isTracked, "the value is not defined");
        if (state.reg == Register::None)
        {
            check(state.isInSlot, "the value is lost");
            const Register reg = allocate(state.info.storage);
            machine.load(reg, state.slot, state.info);
            occupy(reg, value);
            state.reg = reg;
        }
        pin(state.reg);
        return state.reg;
    }

    // Makes sure that the slot holds the value, and returns its place.
    std::int32_t store(Value value)
    {
        State& state = states[value.index()];
        if (!state.isInSlot)
        {
            check(state.reg != Register::None, "the value is lost");
            if (state.slot == 0)
            {
                state.slot = frame.allocate(state.info.size, state.info.alignment());
                state.ownsSlot = true;
            }
            machine.store(state.slot, state.reg, state.info);
            state.isInSlot = true;
        }
        return state.slot;
    }

    // Returns a pinned register with the value that the caller may change.
    Register take(Value value)
    {
        State& state = states[value.index()];
        const Register old = state.reg;
        if (old == Register::None)
        {
            const Register reg = allocate(state.info.storage);
            machine.load(reg, state.slot, state.info);
            return reg;
        }
        const bool isDisposable = isDying(value) || (state.uses == 0 && state.isInSlot);
        if (isDisposable && !isPinned(old) && !state.isRepeated)
        {
            vacate(old);
            pin(old);
            return old;
        }
        const bool wasPinned = isPinned(old);
        pin(old);
        const Register reg = allocate(state.info.storage);
        machine.copy(reg, old, state.info);
        if (!wasPinned)
        {
            pinned &= ~bit(old);
        }
        return reg;
    }

    // Registers

    // A free register, pinned until the end of the instruction.
    Register allocate(Storage storage)
    {
        const std::uint32_t candidates = Machine::allocatable(storage) & ~pinned;
        check(candidates != 0, "every register is pinned");
        const std::uint32_t free = candidates & ~occupied;
        const std::uint32_t best =
            (free & ~Machine::preserved) != 0 ? free & ~Machine::preserved : free;
        const Register reg = best != 0 ? fromBits(best) : chooseVictim(candidates);
        if (best == 0)
        {
            evict(reg);
        }
        pin(reg);
        return reg;
    }

    // Makes a certain register free and pins it. If `wanted` was in it, the register still has
    // its bits. The register must not be pinned.
    void reserve(Register reg, Value wanted = {})
    {
        check(!isPinned(reg), "the register is in use");
        pin(reg);
        const Value occupant = occupants[index(reg)];
        if (!occupant.isValid())
        {
            return;
        }
        State& state = states[occupant.index()];
        if (state.isInSlot || (occupant == wanted && isDying(occupant) && !state.isRepeated))
        {
            vacate(reg);
            return;
        }
        const std::uint32_t free = Machine::allocatable(state.info.storage) & ~pinned & ~occupied;
        if (free == 0)
        {
            evict(reg);
            return;
        }
        const Register other = fromBits(free);
        machine.copy(other, reg, state.info);
        vacate(reg);
        occupy(other, occupant);
        state.reg = other;
    }

    // Puts the value into a certain register, which the caller may change. The register must be
    // free, reserved by the caller, or not pinned.
    void takeInto(Register reg, Value value)
    {
        const State& state = states[value.index()];
        if (state.reg == reg && isPinned(reg))
        {
            // Another operand is the same value and has to keep it.
            check(state.isRepeated, "the register is in use");
            store(value);
            vacate(reg);
            return;
        }
        const bool isThere = state.reg == reg;
        if (isThere || !isPinned(reg))
        {
            reserve(reg, value);
        }
        if (isThere)
        {
            return;
        }
        if (state.reg != Register::None)
        {
            machine.copy(reg, state.reg, state.info);
        }
        else
        {
            check(state.isInSlot, "the value is lost");
            machine.load(reg, state.slot, state.info);
        }
    }

    void pin(Register reg)
    {
        pinned |= bit(reg);
        everUsed |= bit(reg);
    }

    // The pinned registers. Restoring an earlier set unpins everything pinned since.
    [[nodiscard]] std::uint32_t pins() const { return pinned; }

    void restorePins(std::uint32_t earlier) { pinned = earlier; }

    void unpin(Register reg) { pinned &= ~bit(reg); }

    [[nodiscard]] bool isPinned(Register reg) const { return (pinned & bit(reg)) != 0; }

    // Writes the values in the given registers to their slots if anything still needs them after
    // this instruction.
    void storeForCall(std::uint32_t registers)
    {
        for (std::uint32_t rest = occupied & registers; rest != 0; rest &= rest - 1)
        {
            const Register reg = fromBits(rest);
            const Value value = occupants[index(reg)];
            if (!isDying(value))
            {
                store(value);
            }
        }
    }

    void forgetRegisters(std::uint32_t registers)
    {
        for (std::uint32_t rest = occupied & registers; rest != 0; rest &= rest - 1)
        {
            vacate(fromBits(rest));
        }
    }

    // Unpins all registers and forgets the values that are no longer needed.
    void finishInstruction()
    {
        for (const Value value : dying)
        {
            forget(value);
        }
        dying.clear();
        pinned = 0;
        ++instruction;
    }

    // Blocks

    void startBlock(std::uint32_t newPosition, bool keepsRegisters)
    {
        position = newPosition;
        if (!keepsRegisters)
        {
            forgetRegisters(~std::uint32_t{0});
        }
    }

    // Writes the values that other blocks need to their slots.
    void storeLive()
    {
        for (std::uint32_t rest = occupied; rest != 0; rest &= rest - 1)
        {
            const Value value = occupants[index(fromBits(rest))];
            if (plan->lastPosition(value) > position)
            {
                store(value);
            }
        }
    }

    // Forgets the values that no block after the current one needs.
    void finishBlock()
    {
        for (Value value = expiring[position]; value.isValid();)
        {
            const Value next = states[value.index()].nextExpiring;
            forget(value);
            value = next;
        }
    }

private:
    struct State
    {
        StorageInfo info;
        std::uint32_t uses = 0;
        std::int32_t slot = 0; // Relative to the frame pointer. Zero means none.
        Value nextExpiring;    // Links the values whose last block is the same.
        Register reg = Register::None;
        bool isTracked = false;
        bool isInSlot = false; // The slot holds the value.
        bool ownsSlot = false;
        bool isRepeated = false; // The instruction has the value as several operands.
        std::uint32_t lastInstruction = 0xffffffff;
    };

    static std::uint32_t bit(Register reg) { return std::uint32_t{1} << index(reg); }

    static std::size_t index(Register reg) { return static_cast<std::size_t>(reg); }

    static Register fromBits(std::uint32_t bits)
    {
        return static_cast<Register>(std::countr_zero(bits));
    }

    State& start(Value value, const StorageInfo& info)
    {
        State& state = states[value.index()];
        state.info = info;
        state.uses = plan->useCount(value);
        state.isTracked = true;
        if (isNeededLater(value))
        {
            const std::uint32_t last = plan->lastPosition(value);
            state.nextExpiring = expiring[last];
            expiring[last] = value;
        }
        return state;
    }

    void occupy(Register reg, Value value)
    {
        check(!occupants[index(reg)].isValid(), "the register already holds a value");
        occupants[index(reg)] = value;
        occupied |= bit(reg);
        everUsed |= bit(reg);
    }

    // Whether later blocks need the value, or a jump back at the end of this one.
    [[nodiscard]] bool isNeededLater(Value value) const
    {
        return plan->lastPosition(value) > position || plan->isCircular(value);
    }

    // Breaks the tie between a register and its value.
    void vacate(Register reg)
    {
        states[occupants[index(reg)].index()].reg = Register::None;
        occupants[index(reg)] = {};
        occupied &= ~bit(reg);
    }

    void evict(Register reg)
    {
        const Value value = occupants[index(reg)];
        store(value);
        vacate(reg);
    }

    // Prefers a value whose slot is up to date. Otherwise takes turns.
    Register chooseVictim(std::uint32_t candidates)
    {
        for (std::uint32_t rest = candidates; rest != 0; rest &= rest - 1)
        {
            const Register reg = fromBits(rest);
            if (states[occupants[index(reg)].index()].isInSlot)
            {
                return reg;
            }
        }
        const std::uint32_t later = candidates & ~((std::uint32_t{2} << turn) - 1);
        const Register reg = fromBits(later != 0 ? later : candidates);
        turn = static_cast<std::uint32_t>(index(reg)) & 31;
        return reg;
    }

    void forget(Value value)
    {
        State& state = states[value.index()];
        if (state.reg != Register::None)
        {
            vacate(state.reg);
        }
        if (state.ownsSlot)
        {
            frame.release(state.slot, state.info.size);
            state.ownsSlot = false;
        }
        state.slot = 0;
        state.isInSlot = false;
    }

    Machine& machine;
    const LivePlan* plan = nullptr;
    SmallVector<State, 0> states;
    SmallVector<Value, 0> expiring; // The first value for each last position.
    SmallVector<Value, 8> dying;    // Values that the current instruction uses up.
    std::array<Value, Machine::registerCount> occupants = {};
    std::uint32_t occupied = 0;
    std::uint32_t pinned = 0; // Registers that the current instruction uses.
    std::uint32_t everUsed = 0;
    std::uint32_t position = 0; // The block in the order.
    std::uint32_t turn = 0;
    std::uint32_t instruction = 0; // Counts the instructions so far.
};

} // namespace blitz::codegen
