#pragma once

#include "blitz/base/hashMap.hpp"
#include "blitz/lil/module.hpp"
#include "lil/tokenReader.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace blitz::lil
{

// Reads the body of one function. All symbols of the module must exist already.
class FunctionParser
{
public:
    // The reader stands after the opening brace. Empty parameter names stand for missing ones.
    FunctionParser(TokenReader& tokenReader, Function& target,
                   std::span<const Token> parameterNames)
        : reader(tokenReader), function(target), parameterTokens(parameterNames)
    {}

    // Reads up to the closing brace. Returns false after reporting errors.
    bool run();

private:
    // An operand whose value is defined later in the text.
    struct Fixup
    {
        Instruction instruction;
        std::uint32_t operand;
        Token name;
    };

    // The parts of an instruction before it exists.
    struct Draft
    {
        InstructionInfo info;
        SmallVector<Value, 8> operands;
        SmallVector<Fixup, 4> fixups;

        struct Target
        {
            Block block;
            std::size_t firstArgument;
            Value caseValue;
            std::uint32_t weight;
        };

        SmallVector<Target, 4> targets;
        SmallVector<Type, 2> results;
        SmallVector<std::uint32_t, 16> lanes;
    };

    bool findBlocks();
    void recover();
    bool readSlots();
    bool readBlockStart();
    bool readInstruction();
    bool resolveFixups();
    bool define(const Token& name, Value value);

    bool readOperationName(InstructionInfo& info);
    bool readTypedName(InstructionInfo& info, std::string_view name);
    bool readFlags(InstructionInfo& info, std::string_view names);
    bool readOperands(Draft& draft);
    bool readCall(Draft& draft);
    bool readEnd(Draft& draft);
    bool readDetails(Draft& draft);
    bool readClasses(Draft& draft);
    bool readLanes(Draft& draft);
    bool readOrdering(Ordering& ordering);
    bool readTarget(Draft& draft, std::size_t implicitArguments = 0, Value caseValue = {});

    [[nodiscard]] bool isAtBlockName() const;
    [[nodiscard]] Block findBlock(const Token& token) const;

    // Reads one operand into the draft.
    bool readOperand(Draft& draft, Type expected);
    std::optional<Value> readConstant(Type expected);
    std::optional<Value> readScalarConstant(Type type);
    std::optional<Value> readVectorConstant(Type type);

    TokenReader& reader;
    Function& function;
    std::span<const Token> parameterTokens;
    HashMap<std::string_view, Value> values;
    HashMap<std::string_view, Block> blocks;
    HashMap<std::uint32_t, Block> labels; // By the position of the token.
    SmallVector<Fixup, 0> waiting;
    Block current; // Invalid among the floating operations.
    std::size_t errorCount = 0;
};

} // namespace blitz::lil
