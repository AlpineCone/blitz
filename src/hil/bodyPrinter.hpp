#pragma once

#include "blitz/hil/module.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::hil
{

// Whether the text around an expression tells its type.
enum class Context : std::uint8_t
{
    Unknown,
    Typed
};

// Writes the code of one body as text.
class BodyPrinter
{
public:
    BodyPrinter(const Module& owner, const Body& source, std::string& output);

    // The name of a variable, which becomes visible with this call.
    std::string_view declare(Local local);
    void printValue(Node node, int weakest = 0, Context context = Context::Typed);
    void printBlock(Node node); // With braces around it.

private:
    void line(); // Starts a new line.

    void write(std::string_view text) { output += text; }

    void writeType(Type type) { output += types.toString(type); }

    void writeName(Name name);
    void writeSymbol(Symbol symbol);

    // Whether the text of the node tells its type without help.
    [[nodiscard]] bool standsAlone(Node node) const;
    [[nodiscard]] Context contextBeside(Node other) const;
    void printNumber(Node node, Context context);
    void printFloat(Node node, Context context);
    void printZero(Node node, Context context);
    void printList(Node node, Context context);
    void printConversion(Node node, Context context);
    void printCatch(Node node);
    void printIs(Node node);
    void printBuiltin(Node node);
    void printCall(Node node);
    void printArguments(std::span<const Node> arguments);
    void printParts(std::span<const Node> parts);
    // The base of a member or element, without a `.*` that happens on its own.
    void printBase(Node base);
    void printMatch(Node node, Context context);

    void printStatement(Node node);
    void printStatements(Node block);
    void printSimple(Node node); // Without the semicolon.
    void printIf(Node node);
    void printFor(Node node);
    void printForIn(Node node);
    void printSwitch(Node node);
    void printLabel(Loop loop);
    void findLabels();

    const Module& module;
    const TypeTable& types;
    const Body& body;
    std::string& output;
    std::size_t depth = 0;
    std::vector<std::string> localNames;
    std::vector<std::string> loopNames;
    std::vector<Local> visible;
    std::vector<Loop> openLoops;
};

[[nodiscard]] std::string quoteText(std::string_view content);

} // namespace blitz::hil
