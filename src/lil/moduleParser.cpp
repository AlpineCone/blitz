#include "blitz/lil/text.hpp"
#include "lil/functionParser.hpp"
#include "lil/tokenReader.hpp"

#include <format>
#include <utility>
#include <vector>

namespace blitz::lil
{
namespace
{

// Reads a module in two steps. The first one creates every symbol and skips the bodies, so that
// the second one can look up names that the text defines later.
class ModuleParser
{
public:
    ModuleParser(const SourceManager& sources, SourceFile file, Diagnostics& sink)
        : tokens(tokenize(sources.text(file))), reader(sources, file, tokens, sink)
    {}

    std::unique_ptr<Module> run(std::optional<Target> target)
    {
        if (reader.acceptWord("target"))
        {
            const Token token = reader.peek();
            const std::optional<std::string> name = reader.readText();
            if (!name)
            {
                return nullptr;
            }
            const Result<Target> parsed = Target::parse(*name);
            if (!parsed)
            {
                reader.fail(token, parsed.error().message);
                return nullptr;
            }
            target = *parsed;
        }
        if (!target)
        {
            reader.failExpecting("a target, such as `target \"x86_64-linux-gnu\"`");
            return nullptr;
        }
        module = std::make_unique<Module>(*target);
        while (!reader.isAt(TokenKind::End))
        {
            if (!readDeclaration())
            {
                return nullptr;
            }
        }
        bool isComplete = true;
        for (const Body& body : bodies)
        {
            reader.position = body.position;
            isComplete &=
                module->function(body.symbol) != nullptr
                    ? FunctionParser(reader, *module->function(body.symbol), body.parameterNames)
                          .run()
                    : readContent(*module->global(body.symbol));
        }
        return isComplete ? std::move(module) : nullptr;
    }

private:
    struct Body
    {
        Symbol symbol;
        std::size_t position; // Of the token after the opening brace.
        SmallVector<Token, 4> parameterNames;
    };

    struct Header
    {
        Linkage linkage = Linkage::Internal;
        Visibility visibility = Visibility::Default;
        bool isExtern = false;
    };

    bool readDeclaration()
    {
        Header header;
        bool hasLinkage = false;
        while (true)
        {
            const Token token = reader.peek();
            std::optional<Linkage> linkage;
            if (reader.acceptWord("export"))
            {
                linkage = Linkage::Export;
            }
            else if (reader.acceptWord("weak"))
            {
                linkage = Linkage::Weak;
            }
            else if (reader.acceptWord("once"))
            {
                linkage = Linkage::Once;
            }
            else if (reader.acceptWord("extern"))
            {
                header.isExtern = true;
            }
            else if (reader.acceptWord("hidden"))
            {
                header.visibility = Visibility::Hidden;
            }
            else if (reader.acceptWord("protected"))
            {
                header.visibility = Visibility::Protected;
            }
            else
            {
                break;
            }
            if (linkage)
            {
                if (std::exchange(hasLinkage, true))
                {
                    return reader.fail(token, "`export`, `weak` and `once` exclude each other");
                }
                header.linkage = *linkage;
            }
        }
        if (header.isExtern && !hasLinkage)
        {
            header.linkage = Linkage::Export;
        }
        if (reader.acceptWord("fn"))
        {
            return readFunction(header);
        }
        if (reader.isAtWord("var") || reader.isAtWord("const"))
        {
            return readGlobal(header);
        }
        return reader.failExpecting("`fn`, `var` or `const`");
    }

    std::optional<std::string> readNewName()
    {
        const Token token = reader.peek();
        std::optional<std::string> name = reader.readSymbolName();
        if (name && module->find(*name).isValid())
        {
            reader.fail(token, std::format("`{}` is defined twice", reader.spelling(token)));
            return std::nullopt;
        }
        return name;
    }

    // Reads `section` and `align`, which may follow each other in any order.
    bool readPlacement(std::optional<std::string>& section, std::uint64_t& alignment)
    {
        while (true)
        {
            if (reader.acceptWord("section"))
            {
                if (!reader.readPunctuation('('))
                {
                    return false;
                }
                section = reader.readText();
                if (!section || !reader.readPunctuation(')'))
                {
                    return false;
                }
            }
            else if (reader.acceptWord("align"))
            {
                if (!reader.readAlignment(alignment))
                {
                    return false;
                }
            }
            else
            {
                return true;
            }
        }
    }

    void finish(Symbol symbol, const Header& header, const std::optional<std::string>& section,
                std::uint64_t alignment)
    {
        SymbolInfo& info = module->info(symbol);
        info.visibility = header.visibility;
        info.alignment = static_cast<std::uint32_t>(alignment);
        if (section)
        {
            module->setSection(symbol, *section);
        }
    }

    bool readFunction(const Header& header)
    {
        const std::optional<std::string> name = readNewName();
        if (!name || !reader.readPunctuation('('))
        {
            return false;
        }
        Signature signature;
        SmallVector<Token, 4> names;
        while (!reader.isAt(')'))
        {
            if (reader.isAt(TokenKind::Ellipsis))
            {
                reader.advance();
                signature.isVariadic = true;
                break;
            }
            if (!reader.readParameter(signature.parameters.emplace()))
            {
                return false;
            }
            Token& parameterName = names.emplace();
            if (reader.isAt(TokenKind::Local))
            {
                parameterName = reader.peek();
                reader.advance();
            }
            if (!reader.accept(','))
            {
                break;
            }
        }
        signature.convention =
            header.linkage == Linkage::Internal ? CallingConvention::Auto : CallingConvention::C;
        if (!reader.readPunctuation(')') || !reader.readSignatureEnd(signature))
        {
            return false;
        }
        bool isCold = false;
        InlineHint hint = InlineHint::None;
        while (true)
        {
            if (reader.acceptWord("cold"))
            {
                isCold = true;
            }
            else if (reader.acceptWord("inline"))
            {
                hint = InlineHint::Prefer;
            }
            else if (reader.acceptWord("noinline"))
            {
                hint = InlineHint::Never;
            }
            else
            {
                break;
            }
        }
        std::optional<std::string> section;
        std::uint64_t alignment = 0;
        if (!readPlacement(section, alignment))
        {
            return false;
        }
        Function& function = module->addFunction(*name, signature, header.linkage);
        function.isCold = isCold;
        function.inlineHint = hint;
        finish(function.symbol(), header, section, alignment);
        return header.isExtern || skipBody(function.symbol(), names);
    }

    bool readGlobal(const Header& header)
    {
        Global global{.isConst = reader.isAtWord("const"), .isDeclaration = header.isExtern};
        reader.advance();
        global.isThreadLocal = reader.acceptWord("threadlocal");
        const std::optional<std::string> name = readNewName();
        std::optional<std::string> section;
        std::uint64_t alignment = 0;
        if (!name || !readPlacement(section, alignment))
        {
            return false;
        }
        const Symbol symbol = module->addGlobal(*name, std::move(global), header.linkage);
        finish(symbol, header, section, alignment);
        return header.isExtern || skipBody(symbol, SmallVector<Token, 4>());
    }

    bool skipBody(Symbol symbol, const SmallVector<Token, 4>& parameterNames)
    {
        const Token start = reader.peek();
        if (!reader.readPunctuation('{'))
        {
            return false;
        }
        bodies.push_back(
            {.symbol = symbol, .position = reader.position, .parameterNames = parameterNames});
        while (!reader.isAt('}'))
        {
            if (reader.isAt(TokenKind::End))
            {
                return reader.fail(start, "this `{` is never closed");
            }
            reader.advance();
        }
        reader.advance();
        return true;
    }

    // Reads the items of a global up to the closing brace.
    bool readContent(Global& global)
    {
        while (!reader.isAt('}'))
        {
            const Token start = reader.peek();
            if (reader.acceptWord("zero"))
            {
                std::uint64_t count = 0;
                if (!reader.readCount(count,
                                      module->layout().largestObjectSize() - global.zeroTail))
                {
                    return false;
                }
                global.zeroTail += count;
            }
            else
            {
                if (global.zeroTail > largestInnerZeros)
                {
                    return reader.fail(start, "a block of zeros this large must come last");
                }
                // Only zeros at the end are stored as a count.
                global.bytes.resize(global.bytes.size() + std::exchange(global.zeroTail, 0));
                if (reader.acceptWord("bytes"))
                {
                    const std::optional<std::string> text = reader.readText();
                    if (!text)
                    {
                        return false;
                    }
                    global.bytes.insert(global.bytes.end(), text->begin(), text->end());
                }
                else if (!readItem(global))
                {
                    return false;
                }
            }
            if (!reader.accept(',') && !reader.isAt('}'))
            {
                return reader.failExpecting("`,` or `}`");
            }
        }
        return true;
    }

    // Reads a typed constant.
    bool readItem(Global& global)
    {
        const std::optional<Type> type = reader.readType();
        if (!type)
        {
            return false;
        }
        const Token token = reader.peek();
        const std::uint64_t size = memoryLayout(*type, module->layout()).size;
        const std::size_t offset = global.bytes.size();
        global.bytes.resize(offset + size);
        if (type->isPointer())
        {
            return reader.acceptWord("null") || readAddress(global, offset);
        }
        if (type->isVector())
        {
            return reader.fail(token, "write the lanes of a vector as separate items");
        }
        std::optional<WideInt> bits;
        if (type->isInt())
        {
            bits = reader.readInt(*type);
        }
        else if (const std::optional<FloatValue> value = reader.readFloat(*type))
        {
            bits = value->toBits();
        }
        if (!bits)
        {
            return false;
        }
        for (std::size_t index = 0; index < size && index * 8 < bits->width(); ++index)
        {
            const std::uint64_t word = bits->asWords()[index / 8];
            global.bytes[offset + index] = static_cast<std::uint8_t>(word >> (index % 8 * 8));
        }
        return true;
    }

    bool readAddress(Global& global, std::size_t offset)
    {
        const Token token = reader.peek();
        const std::optional<std::string> name = reader.readSymbolName();
        if (!name)
        {
            return false;
        }
        const Symbol symbol = module->find(*name);
        if (!symbol.isValid())
        {
            return reader.fail(token, std::format("`{}` is not defined", reader.spelling(token)));
        }
        std::uint64_t distance = 0;
        const bool isNegative = reader.isAt('-');
        if ((reader.accept('+') || reader.accept('-')) &&
            !reader.readCount(distance, module->layout().largestObjectSize()))
        {
            return false;
        }
        const auto addend = static_cast<std::int64_t>(distance);
        global.addresses.push_back(
            {.offset = offset, .symbol = symbol, .addend = isNegative ? -addend : addend});
        return true;
    }

    static constexpr std::uint64_t largestInnerZeros = std::uint64_t{1} << 30;

    SmallVector<Token, 0> tokens;
    TokenReader reader;
    std::unique_ptr<Module> module;
    std::vector<Body> bodies;
};

} // namespace

std::unique_ptr<Module> parse(const SourceManager& sources, SourceFile file,
                              Diagnostics& diagnostics, std::optional<Target> defaultTarget)
{
    return ModuleParser(sources, file, diagnostics).run(defaultTarget);
}

} // namespace blitz::lil
