#include "hil/bodyParser.hpp"

#include <format>
#include <string>
#include <utility>

// Names and other things that all parts need.
namespace blitz::hil
{

Node BodyParser::syntaxError(std::string_view wanted)
{
    cursor.failExpecting(wanted);
    return errorHere({});
}

// Gives up on the whole body.
Node BodyParser::errorHere(std::string message)
{
    if (!message.empty())
    {
        cursor.fail(cursor.currentLocation(), std::move(message));
    }
    return builder.invalid();
}

BodyParser::Nesting::Nesting(BodyParser& owner) : parser(owner)
{
    // Each level needs some space on the stack. Parentheses and blocks with a statement in front
    // take up two.
    constexpr std::uint32_t limit = 2000;
    ++parser.depth;
    if (parser.depth > limit)
    {
        parser.cursor.fail(parser.cursor.currentLocation(), "this code is nested too deeply");
    }
}

Local BodyParser::findLocal(Name name) const
{
    for (std::size_t index = names.size(); index != 0; --index)
    {
        if (names[index - 1].name == name)
        {
            return names[index - 1].local;
        }
    }
    return {};
}

std::optional<Local> BodyParser::declare(std::string_view name, Type type, bool isConst,
                                         SourceLocation location)
{
    if (cursor.hasFailed() || !type.isValid())
    {
        return std::nullopt;
    }
    const Name handle = module.names.intern(name);
    if (findLocal(handle).isValid() || declarations.findType(name).isValid())
    {
        cursor.fail(location, std::format("something else has the name `{}` here", name));
        return std::nullopt;
    }
    builder.setLocation(location);
    const Local local = builder.addLocal(handle, type, isConst);
    names.push({.name = handle, .local = local});
    return local;
}

Local BodyParser::addParameter(std::string_view name, Type type, SourceLocation location)
{
    builder.setLocation(location);
    const Name handle = name.empty() ? Name() : module.names.intern(name);
    const Local local = builder.addLocal(handle, type, false, true);
    if (handle.isValid())
    {
        if (findLocal(handle).isValid() || declarations.findType(name).isValid())
        {
            cursor.fail(location, std::format("something else has the name `{}` here", name));
        }
        names.push({.name = handle, .local = local});
    }
    return local;
}

} // namespace blitz::hil
