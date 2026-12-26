#include "blitz/hil/verifier.hpp"

#include "base/deepStack.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace blitz::hil
{
namespace
{

// The variables that surely have a value at one point of the code.
class Assigned
{
public:
    // At a point that is never reached, everything holds.
    bool isReachable = true;

    [[nodiscard]] bool has(Local local) const
    {
        const std::size_t word = local.index() / 64;
        return !isReachable ||
               (word < words.size() && (words[word] >> (local.index() % 64) & 1) != 0);
    }

    void set(Local local, bool isAssigned)
    {
        const std::size_t word = local.index() / 64;
        if (word >= words.size())
        {
            words.resize(word + 1);
        }
        const std::uint64_t mask = std::uint64_t{1} << (local.index() % 64);
        words[word] = isAssigned ? words[word] | mask : words[word] & ~mask;
    }

    // Keeps what holds on both ways to a point.
    void join(const Assigned& other)
    {
        if (!other.isReachable)
        {
            return;
        }
        if (!isReachable)
        {
            *this = other;
            return;
        }
        words.resize(std::min(words.size(), other.words.size()));
        for (std::size_t index = 0; index < words.size(); ++index)
        {
            words[index] &= other.words[index];
        }
    }

private:
    std::vector<std::uint64_t> words;
};

Assigned unreachable()
{
    Assigned state;
    state.isReachable = false;
    return state;
}

// Names the function in messages that have no place in a source file.
void report(const Module& module, Symbol symbol, SourceLocation location,
            const std::string& message, Diagnostics& diagnostics)
{
    diagnostics.error(location, location.isValid()
                                    ? message
                                    : std::format("in `{}`: {}", module.name(symbol), message));
}

class BodyVerifier
{
public:
    BodyVerifier(const Module& owner, Symbol target, const Body& source, Diagnostics& sink)
        : module(owner), types(owner.types), symbol(target), body(source), diagnostics(sink),
          declared(source.localCount()), exits(source.loopCount())
    {}

    void verifyFunction()
    {
        const Function& function = *module.function(symbol);
        for (std::size_t index = 0; index < types.members(function.type).size(); ++index)
        {
            declare(Local(index), true);
        }
        visit(body.root);
        if (!state.isReachable)
        {
            return;
        }
        const Type result = types.element(function.type);
        const Type value =
            types.kind(result) == TypeKind::ErrorResult ? types.element(result) : result;
        if (types.kind(value) != TypeKind::Void)
        {
            diagnostics.error(module.info(symbol).location,
                              std::format("`{}` can end without {}", module.name(symbol),
                                          types.kind(value) == TypeKind::Never
                                              ? "leaving the program or looping"
                                              : "returning a value"));
        }
    }

    void verifyValue() { visit(body.root); }

private:
    struct Exits
    {
        Assigned atBreak = unreachable();
        std::size_t deferDepth = 0;
        bool isOpen = false;
    };

    void error(Node place, const std::string& message)
    {
        report(module, symbol, body.location(place), message, diagnostics);
    }

    [[nodiscard]] std::string nameOf(Local local) const
    {
        const Name name = body.data(local).name;
        return name.isValid() ? std::format("`{}`", module.text(name))
                              : std::string("this variable");
    }

    void declare(Local local, bool hasValue)
    {
        declared[local.index()] = true;
        visible.push_back(local);
        state.set(local, hasValue);
    }

    void use(Node node)
    {
        const Local local = body.local(node);
        if (!declared[local.index()])
        {
            error(node, std::format("{} is not declared here", nameOf(local)));
            declared[local.index()] = true;
        }
        else if (!state.has(local))
        {
            error(node, std::format("{} may not have a value yet", nameOf(local)));
        }
        else
        {
            return;
        }
        // Reports each variable once on every way.
        state.set(local, true);
    }

    void visitAll(std::span<const Node> nodes)
    {
        for (const Node node : nodes)
        {
            visit(node);
        }
    }

    // Hides the variables that were declared since `visible` had the given size, except for the
    // last ones.
    void leaveScope(std::size_t start, std::size_t keptCount = 0)
    {
        const std::size_t end = visible.size() - keptCount;
        for (std::size_t index = start; index < end; ++index)
        {
            declared[visible[index].index()] = false;
        }
        visible.erase(visible.begin() + static_cast<std::ptrdiff_t>(start),
                      visible.begin() + static_cast<std::ptrdiff_t>(end));
    }

    void visitBlock(std::span<const Node> statements)
    {
        const std::size_t outer = visible.size();
        for (const Node statement : statements)
        {
            const std::size_t start = visible.size();
            visit(statement);
            const NodeKind kind = body.kind(statement);
            leaveScope(start, kind == NodeKind::Declare  ? 1
                              : kind == NodeKind::Unpack ? body.children(statement).size() - 1
                                                         : 0);
        }
        leaveScope(outer);
    }

    // Leaves the state for when the condition holds, and returns the one for when it does not.
    Assigned visitCondition(Node node)
    {
        const auto children = body.children(node);
        switch (body.kind(node))
        {
        case NodeKind::Bool:
        {
            Assigned other = state;
            (body.data(node).number != 0 ? other : state) = unreachable();
            return other;
        }
        case NodeKind::And:
        {
            Assigned other = visitCondition(children[0]);
            other.join(visitCondition(children[1]));
            return other;
        }
        case NodeKind::Or:
        {
            Assigned first = visitCondition(children[0]);
            std::swap(state, first);
            Assigned other = visitCondition(children[1]);
            state.join(first);
            return other;
        }
        case NodeKind::Unary:
        {
            Assigned other = visitCondition(children[0]);
            std::swap(state, other);
            return other;
        }
        case NodeKind::Is:
        {
            visit(children[0]);
            Assigned other = state;
            for (const Node part : children.subspan(1))
            {
                declare(body.local(part), true);
                other.set(body.local(part), false);
            }
            return other;
        }
        default:
            visit(node);
            return state;
        }
    }

    void openLoop(Node node)
    {
        exits[body.data(node).number] = {.deferDepth = deferDepth, .isOpen = true};
    }

    // Continues after the loop. `atEnd` is the state when its condition fails.
    void closeLoop(Node node, const Assigned& atEnd)
    {
        Exits& loop = exits[body.data(node).number];
        loop.isOpen = false;
        state = atEnd;
        state.join(loop.atBreak);
    }

    void visitJump(Node node)
    {
        Exits& loop = exits[body.data(node).number];
        if (!loop.isOpen)
        {
            error(node, "this loop is not around here");
        }
        else if (loop.deferDepth != deferDepth)
        {
            error(node, "`defer` cannot leave the code around it");
        }
        else if (body.kind(node) == NodeKind::Break)
        {
            loop.atBreak.join(state);
        }
        state = unreachable();
    }

    void visitCases(Node node)
    {
        const auto children = body.children(node);
        visit(children[0]);
        const bool isMatch = body.kind(node) == NodeKind::Match;
        const Assigned start = state;
        Assigned result = unreachable();
        for (std::size_t index = 1; index < children.size(); ++index)
        {
            // Falling into a case adds nothing, because the state never loses variables.
            state = start;
            const auto parts = body.children(children[index]);
            const Node content = parts.back();
            if (isMatch)
            {
                for (const Node part : parts.first(parts.size() - 1))
                {
                    declare(body.local(part), true);
                }
            }
            else if (index + 1 < children.size() && body.kind(content) == NodeKind::Block &&
                     !body.children(content).empty())
            {
                allowedFallthrough = body.children(content).back();
            }
            visit(content);
            result.join(state);
        }
        state = result;
    }

    void visitStore(Node place)
    {
        // Writing all of a variable gives it a value. Everything else needs one.
        if (body.kind(place) == NodeKind::Variable && declared[body.local(place).index()])
        {
            state.set(body.local(place), true);
            return;
        }
        visit(place);
    }

    void visit(Node node)
    {
        const NodeData& item = body.data(node);
        const auto children = body.children(node);
        switch (item.kind)
        {
        case NodeKind::Variable:
            use(node);
            return;
        case NodeKind::Block:
            visitBlock(children);
            return;
        case NodeKind::And:
        case NodeKind::Or:
        case NodeKind::Is:
            state.join(visitCondition(node));
            return;
        case NodeKind::Select:
        case NodeKind::If:
        {
            Assigned other = visitCondition(children[0]);
            visit(children[1]);
            std::swap(state, other);
            visit(children[2]);
            state.join(other);
            return;
        }
        case NodeKind::Try:
            visit(children[0]);
            if (deferDepth != 0)
            {
                error(node, "`defer` cannot leave the code around it");
            }
            return;
        case NodeKind::Catch:
        {
            visit(children[0]);
            Assigned good = state;
            if (children.size() == 3)
            {
                declare(body.local(children[2]), true);
            }
            visit(children[1]);
            state.join(good);
            return;
        }
        case NodeKind::Declare:
            visitAll(children);
            declare(Local(item.number), !children.empty());
            return;
        case NodeKind::Unpack:
            visit(children[0]);
            for (const Node part : children.subspan(1))
            {
                declare(body.local(part), true);
            }
            return;
        case NodeKind::Assign:
            if (body.kind(children[0]) != NodeKind::Variable)
            {
                visit(children[0]);
            }
            visit(children[1]);
            if (body.kind(children[0]) == NodeKind::Variable)
            {
                visitStore(children[0]);
            }
            return;
        case NodeKind::While:
        {
            openLoop(node);
            const Assigned atEnd = visitCondition(children[0]);
            visit(children[1]);
            closeLoop(node, atEnd);
            return;
        }
        case NodeKind::For:
        {
            visit(children[0]);
            openLoop(node);
            const Assigned atEnd = visitCondition(children[1]);
            const Assigned inside = state;
            visit(children[3]);
            // The step also runs after `continue`.
            state = inside;
            visit(children[2]);
            closeLoop(node, atEnd);
            return;
        }
        case NodeKind::ForEach:
        case NodeKind::ForRange:
        {
            const bool isRange = item.kind == NodeKind::ForRange;
            visit(isRange ? children[1] : children[2]);
            if (isRange)
            {
                visit(children[2]);
            }
            const Assigned atEnd = state;
            openLoop(node);
            declare(body.local(children[0]), true);
            if (!isRange && body.kind(children[1]) != NodeKind::Empty)
            {
                declare(body.local(children[1]), true);
            }
            visit(children[3]);
            closeLoop(node, atEnd);
            return;
        }
        case NodeKind::Switch:
        case NodeKind::Match:
            visitCases(node);
            return;
        case NodeKind::Break:
        case NodeKind::Continue:
            visitJump(node);
            return;
        case NodeKind::Fallthrough:
            if (allowedFallthrough != node)
            {
                error(node, "`fallthrough` has to be the last statement of a case, and another "
                            "case has to follow");
            }
            state = unreachable();
            return;
        case NodeKind::Return:
            visitAll(children);
            if (deferDepth != 0)
            {
                error(node, "`defer` cannot leave the code around it");
            }
            state = unreachable();
            return;
        case NodeKind::Defer:
        {
            // It runs later, so it only counts on what has a value now.
            const Assigned before = state;
            ++deferDepth;
            visit(children[0]);
            --deferDepth;
            state = before;
            return;
        }
        default:
            visitAll(children);
            if (item.type.isValid() && types.kind(item.type) == TypeKind::Never)
            {
                state = unreachable();
            }
            return;
        }
    }

    const Module& module;
    const TypeTable& types;
    const Symbol symbol;
    const Body& body;
    Diagnostics& diagnostics;
    Assigned state;
    std::vector<bool> declared;
    std::vector<Local> visible; // Those that are declared, in this order.
    std::vector<Exits> exits;
    std::size_t deferDepth = 0;
    Node allowedFallthrough = {};
};

// Whether the node reads or names something without any effect, so that it can have several
// parents. The index of an element must be a variable or number, because the code could become
// very long otherwise.
bool canBeShared(const Body& body, Node node)
{
    while (true)
    {
        switch (body.kind(node))
        {
        case NodeKind::Member:
        case NodeKind::Deref:
            node = body.child(node, 0);
            break;
        case NodeKind::Element:
        {
            const NodeKind index = body.kind(body.child(node, 1));
            if (index != NodeKind::Variable && index != NodeKind::Integer)
            {
                return false;
            }
            node = body.child(node, 0);
            break;
        }
        default:
            return body.children(node).empty() && body.kind(node) < NodeKind::Block;
        }
    }
}

bool hasEffect(const NodeData& node)
{
    return node.kind == NodeKind::Call || node.kind == NodeKind::Try ||
           (node.kind == NodeKind::Builtin &&
            node.detailAs<BuiltinKind>() >= BuiltinKind::MemoryCopy) ||
           (node.kind > NodeKind::Block && node.kind != NodeKind::Range &&
            node.kind != NodeKind::SwitchCase && node.kind != NodeKind::MatchCase);
}

// Checks how the nodes are connected. Everything after this visits them with recursion, which
// needs some space on the stack for each level.
bool verifyShape(const Module& module, Symbol symbol, const Body& body, Diagnostics& diagnostics)
{
    constexpr std::uint32_t limit = 4000;
    const auto fail = [&](Node node, const std::string& message)
    {
        report(module, symbol, body.location(node), message, diagnostics);
        return false;
    };
    // Every node is newer than its children. So the parents of a node come first here.
    std::vector<std::uint32_t> levels(body.nodeCount()); // Zero for nodes that nothing uses.
    levels[body.root.index()] = 1;
    for (std::size_t index = body.nodeCount(); index != 0; --index)
    {
        const Node node(index - 1);
        const std::uint32_t level = levels[node.index()];
        if (level > limit)
        {
            return fail(node, "this code is nested too deeply");
        }
        for (const Node child : body.children(node))
        {
            std::uint32_t& below = levels[child.index()];
            if (level != 0 && below != 0 && !canBeShared(body, child))
            {
                return fail(child, "this value is used more than once; keep it in a variable, "
                                   "such as with `let`");
            }
            below = level == 0 ? below : std::max(below, level + 1);
        }
    }
    // The builders leave nodes behind when they convert something, but those have no effect.
    std::vector<bool> isPart(body.nodeCount());
    for (std::size_t index = body.nodeCount(); index != 0; --index)
    {
        const Node node(index - 1);
        if (levels[node.index()] == 0 && !isPart[node.index()] && hasEffect(body.data(node)))
        {
            return fail(node, "this expression or statement is never used");
        }
        for (const Node child : body.children(node))
        {
            isPart[child.index()] = isPart[child.index()] || (levels[node.index()] == 0 &&
                                                              body.kind(node) != NodeKind::Block);
        }
    }
    return true;
}

bool verifySymbols(const Module& module, Diagnostics& diagnostics)
{
    const std::size_t errors = diagnostics.errorCount();
    bool isValid = true;
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Symbol symbol(index);
        const SymbolInfo& info = module.info(symbol);
        const Function* function = module.function(symbol);
        const Body& body = function != nullptr ? function->body : module.global(symbol)->body;
        if (body.hasErrors())
        {
            // The messages were given when it was built.
            isValid = false;
        }
        else if (body.root.isValid())
        {
            if (verifyShape(module, symbol, body, diagnostics))
            {
                BodyVerifier verifier(module, symbol, body, diagnostics);
                function != nullptr ? verifier.verifyFunction() : verifier.verifyValue();
            }
        }
        else if (function != nullptr && !info.isExtern)
        {
            diagnostics.error(info.location, std::format("`{}` has no code", module.name(symbol)));
        }
        else if (!info.isExtern && !module.canBeZero(module.global(symbol)->type))
        {
            diagnostics.error(info.location,
                              std::format("`{}` needs an initial value, because it holds a pointer "
                                          "that must not be null",
                                          module.name(symbol)));
        }
    }
    return isValid && diagnostics.errorCount() == errors;
}

} // namespace

bool verify(const Module& module, Diagnostics& diagnostics)
{
    bool isValid = false;
    runNested(module.depth(), [&] { isValid = verifySymbols(module, diagnostics); });
    return isValid;
}

} // namespace blitz::hil
