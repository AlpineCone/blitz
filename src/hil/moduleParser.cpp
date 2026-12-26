#include "base/deepStack.hpp"
#include "blitz/base/hashMap.hpp"
#include "blitz/hil/text.hpp"
#include "hil/bodyParser.hpp"
#include "types/names.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace blitz::hil
{
namespace
{

enum class Progress : std::uint8_t
{
    Unread,
    Reading,
    Done
};

struct Declaration
{
    std::string_view name;
    SourceLocation place;
    std::size_t start = 0; // Positions of tokens.
    std::size_t end = 0;
    std::size_t content = 0; // The body of a function, or the initial value of a global.
    Type type = {};          // Of a named type.
    Symbol symbol = {};
    Progress header = Progress::Unread;
    Progress body = Progress::Unread;
};

constexpr auto TypeWords = std::to_array<std::string_view>(
    {"struct", "union", "enum", "error", "variant", "packed", "reorder", "align"});

// Reads the file in steps, because the declarations can have any order: first all names, then
// the types and the types of symbols, then the bodies. A constant that a type needs is read as
// soon as something asks for it.
class ModuleParser final : public Declarations
{
public:
    ModuleParser(const SourceManager& sources, SourceFile file, const Target& target,
                 Diagnostics& sink)
        : tokens(tokenize(sources.text(file))), cursor(sources, file, tokens, sink),
          module(std::make_unique<Module>(target)), diagnostics(sink)
    {}

    std::unique_ptr<Module> parse()
    {
        const std::size_t errors = diagnostics.errorCount();
        findDeclarations();
        // Types that contain themselves would confuse everything else, so they end this early.
        for (std::size_t index = 0; index < declarations.size() && !cursor.hasFailed(); ++index)
        {
            if (declarations[index].type.isValid())
            {
                readHeader(index);
            }
        }
        for (std::size_t index = 0; index < declarations.size() && !cursor.hasFailed(); ++index)
        {
            readHeader(index);
        }
        for (std::size_t index = 0; index < declarations.size() && !cursor.hasFailed(); ++index)
        {
            readBody(index);
        }
        return diagnostics.errorCount() == errors ? std::move(module) : nullptr;
    }

    Type findType(std::string_view name) override
    {
        const std::size_t* index = find(name);
        return index != nullptr ? declarations[*index].type : Type();
    }

    Symbol findSymbol(std::string_view name) override
    {
        const std::size_t* index = find(name);
        if (index == nullptr || declarations[*index].type.isValid())
        {
            return {};
        }
        readHeader(*index);
        const Symbol symbol = declarations[*index].symbol;
        if (symbol.isValid() && module->global(symbol) != nullptr &&
            module->global(symbol)->isConst && declarations[*index].body == Progress::Unread)
        {
            readBody(*index);
        }
        return symbol;
    }

    void define(Type type) override
    {
        TypeTable& types = module->types;
        switch (types.kind(type))
        {
        case TypeKind::Array:
        case TypeKind::ErrorResult:
            define(types.element(type));
            break;
        case TypeKind::Tuple:
            for (const Type member : SmallVector<Type, 8>(types.members(type)))
            {
                define(member);
            }
            break;
        case TypeKind::Struct:
        case TypeKind::Union:
        case TypeKind::Enum:
        case TypeKind::Variant:
        case TypeKind::ErrorSet:
        {
            const std::size_t* index = find(module->text(types.name(type)));
            if (index != nullptr && declarations[*index].header == Progress::Unread)
            {
                readHeader(*index);
                if (types.isDefined(type) && types.kind(type) != TypeKind::Enum &&
                    types.kind(type) != TypeKind::ErrorSet)
                {
                    for (const Field& field : SmallVector<Field, 8>(types.fields(type)))
                    {
                        define(field.type);
                    }
                    for (const VariantCase& item :
                         SmallVector<VariantCase, 8>(types.variantCases(type)))
                    {
                        define(item.payload);
                    }
                }
            }
            break;
        }
        default:
            break;
        }
    }

private:
    [[nodiscard]] const std::size_t* find(std::string_view name) const
    {
        const Name handle = module->names.find(name);
        return handle.isValid() ? byName.find(handle) : nullptr;
    }

    void findDeclarations()
    {
        if (cursor.acceptWord("module"))
        {
            module->moduleName = cursor.expectName("the name of the module");
            cursor.expect(";");
        }
        while (!cursor.hasFailed() && !cursor.isAt(TokenKind::End))
        {
            findDeclaration();
        }
    }

    // Finds the end of one declaration, and its name on the way.
    void findDeclaration()
    {
        Declaration item;
        item.start = cursor.currentPosition();
        while (std::ranges::find(TypeWords, cursor.spelling(cursor.peek())) != TypeWords.end() &&
               !item.type.isValid())
        {
            const std::string_view word = cursor.spelling(cursor.peek());
            cursor.advance();
            if (word == "align")
            {
                cursor.expect("(");
                while (!cursor.accept(")") && !cursor.isAt(TokenKind::End))
                {
                    cursor.advance();
                }
            }
            else if (word != "packed" && word != "reorder")
            {
                item.place = cursor.currentLocation();
                item.name = cursor.expectName("the name of a type");
                if (cursor.hasFailed())
                {
                    return;
                }
                item.type = declareType(word, module->names.intern(item.name));
            }
        }
        std::size_t depth = 0;
        bool hasValue = false;
        std::size_t wrongName = item.start; // A word of the language where a name should be.
        while (true)
        {
            if (cursor.isAt(TokenKind::End))
            {
                cursor.failExpecting(item.name.empty() ? "a declaration" : "`;` or `}`");
                return;
            }
            const std::string_view word = cursor.spelling(cursor.peek());
            if (cursor.isAt(TokenKind::Invalid))
            {
                const bool isQuote = word[0] == '"' || word[0] == '\'' || word[0] == '`';
                cursor.fail(cursor.currentLocation(),
                            isQuote ? std::format("this has no closing {}", word[0])
                                    : "nothing in the language starts like this");
                return;
            }
            if (cursor.isAt(TokenKind::Sign))
            {
                const bool opens = word == "(" || word == "[" || word == "{";
                const bool closes = word == ")" || word == "]" || word == "}";
                if (word == "{" && depth == 0 && !hasValue)
                {
                    item.content = cursor.currentPosition();
                }
                if (closes && depth == 0)
                {
                    cursor.failExpecting("a declaration");
                    return;
                }
                depth += opens ? 1U : 0U;
                depth -= closes ? 1U : 0U;
                if (word == "=" && depth == 0 && !hasValue)
                {
                    hasValue = true;
                    item.content = cursor.currentPosition() + 1;
                }
                if (depth == 0 && (word == ";" || (word == "}" && !hasValue)))
                {
                    break;
                }
            }
            else if (item.name.empty() && depth == 0 && cursor.isAt(TokenKind::Word) &&
                     (cursor.isAtSign("(", 1) || cursor.isAtSign("=", 1) ||
                      cursor.isAtSign(";", 1)))
            {
                if (isKeyword(word))
                {
                    wrongName = cursor.currentPosition();
                    cursor.advance();
                    continue;
                }
                item.place = cursor.currentLocation();
                item.name = cursor.expectName("a name");
                continue;
            }
            cursor.advance();
        }
        item.end = cursor.currentPosition();
        cursor.advance();
        if (item.name.empty())
        {
            cursor.moveTo(wrongName);
            if (wrongName != item.start)
            {
                cursor.expectName("a name");
            }
            cursor.failExpecting("a declaration");
            return;
        }
        if (!byName.insert(module->names.intern(item.name), declarations.size()).inserted)
        {
            diagnostics.error(item.place, std::format("there is another `{}` already", item.name));
            return;
        }
        declarations.push_back(item);
    }

    Type declareType(std::string_view word, Name name)
    {
        TypeTable& types = module->types;
        return word == "struct"  ? types.declareStruct(name)
               : word == "union" ? types.declareUnion(name)
               : word == "enum"  ? types.declareEnum(name)
               : word == "error" ? types.declareErrorSet(name)
                                 : types.declareVariant(name);
    }

    // A reader for one part of the file.
    BodyParser readerAt(std::size_t position, Body& body, Type returnType)
    {
        TokenCursor start = cursor;
        start.moveTo(position);
        return {*this, *module, body, returnType, start};
    }

    void readHeader(std::size_t index)
    {
        if (declarations[index].header != Progress::Unread)
        {
            if (declarations[index].header == Progress::Reading)
            {
                diagnostics.error(declarations[index].place,
                                  std::format("`{}` depends on itself", declarations[index].name));
            }
            return;
        }
        declarations[index].header = Progress::Reading;
        Body scratch;
        BodyParser reader = readerAt(declarations[index].start, scratch, {});
        if (declarations[index].type.isValid())
        {
            readTypeDefinition(reader, declarations[index]);
        }
        else
        {
            readSymbol(reader, index);
        }
        declarations[index].header = Progress::Done;
    }

    void readTypeDefinition(BodyParser& reader, const Declaration& item)
    {
        TypeTable& types = module->types;
        TokenCursor& input = reader.cursor;
        RecordOptions options;
        while (true)
        {
            if (input.acceptWord("packed"))
            {
                options.order = FieldOrder::Packed;
            }
            else if (input.acceptWord("reorder"))
            {
                options.order = FieldOrder::Smallest;
            }
            else if (input.acceptWord("align"))
            {
                options.alignment = reader.readAlignment();
            }
            else
            {
                break;
            }
        }
        const SourceLocation wordPlace = input.currentLocation();
        const TypeKind kind = types.kind(item.type);
        const bool isRecord = kind == TypeKind::Struct || kind == TypeKind::Union;
        const bool hasOrder = options.order != FieldOrder::AsWritten;
        if ((hasOrder && kind != TypeKind::Struct) || (options.alignment != 0 && !isRecord))
        {
            input.fail(wordPlace, "this does not work with the word in front of it");
        }
        input.advance();
        input.advance(); // The name.
        switch (kind)
        {
        case TypeKind::Struct:
        case TypeKind::Union:
            readFields(reader, item.type, options);
            break;
        case TypeKind::Enum:
            readEnumerators(reader, item.type);
            break;
        case TypeKind::ErrorSet:
        {
            input.expect("{");
            SmallVector<Name, 16> names;
            while (!input.accept("}"))
            {
                addUnique(input, names);
                if (input.hasFailed() || (!input.isAtSign("}") && !input.expect(",")))
                {
                    break;
                }
            }
            types.defineErrorSet(item.type, names);
            break;
        }
        default:
            readCases(reader, item.type);
            break;
        }
        if (!input.hasFailed() && !isFinite(item.type))
        {
            diagnostics.error(item.place, std::format("`{}` would contain itself", item.name));
            cursor.giveUp();
        }
    }

    // Whether the type does not contain itself. Reports nothing else, because the size may need
    // types that are not known yet.
    bool isFinite(Type type)
    {
        SmallVector<Type, 16> open;
        const auto visit = [&](auto&& self, Type part) -> bool
        {
            const TypeTable& types = module->types;
            const TypeKind kind = types.kind(part);
            if (kind == TypeKind::Array || kind == TypeKind::ErrorResult)
            {
                return self(self, types.element(part));
            }
            if (kind == TypeKind::Tuple)
            {
                return std::ranges::all_of(types.members(part),
                                           [&](Type member) { return self(self, member); });
            }
            const bool isRecord = kind == TypeKind::Struct || kind == TypeKind::Union;
            if (!isRecord && kind != TypeKind::Variant)
            {
                return true;
            }
            if (std::ranges::find(open, part) != open.end())
            {
                return part != type;
            }
            open.push(part);
            const bool isFine =
                isRecord
                    ? std::ranges::all_of(types.fields(part), [&](const Field& field)
            { return self(self, field.type); })
                    : std::ranges::all_of(types.variantCases(part), [&](const VariantCase& item)
            { return self(self, item.payload); });
            open.pop();
            return isFine;
        };
        return visit(visit, type);
    }

    void addUnique(TokenCursor& input, SmallVector<Name, 16>& names)
    {
        const SourceLocation place = input.currentLocation();
        const Name name = module->names.intern(input.nameOf(input.peek()));
        if (!input.isAt(TokenKind::Word))
        {
            input.failExpecting("a name");
            return;
        }
        input.advance();
        if (std::ranges::find(names, name) != names.end())
        {
            input.fail(place, std::format("there is another `{}` already", module->text(name)));
        }
        names.push(name);
    }

    void readFields(BodyParser& reader, Type type, const RecordOptions& options)
    {
        TokenCursor& input = reader.cursor;
        SmallVector<Field, 16> fields;
        SmallVector<Name, 16> names;
        input.expect("{");
        while (!input.hasFailed() && !input.accept("}"))
        {
            Field field;
            if (input.acceptWord("align"))
            {
                field.alignment = reader.readAlignment();
            }
            field.type = readPart(reader, false);
            addUnique(input, names);
            input.expect(";");
            if (!input.hasFailed())
            {
                field.name = names.back();
                fields.push(field);
            }
        }
        module->types.defineRecord(type, fields, options);
    }

    void readCases(BodyParser& reader, Type type)
    {
        TokenCursor& input = reader.cursor;
        SmallVector<VariantCase, 16> cases;
        SmallVector<Name, 16> names;
        input.expect("{");
        while (!input.hasFailed() && !input.accept("}"))
        {
            const Type payload = readPart(reader, true);
            addUnique(input, names);
            input.expect(";");
            if (!input.hasFailed())
            {
                cases.push({.name = names.back(), .payload = payload});
            }
        }
        if (!input.hasFailed() && cases.empty())
        {
            input.fail(input.currentLocation(), "a variant needs at least one case");
        }
        if (cases.empty())
        {
            // Something for the rest of the file to work with.
            cases.push({.name = module->types.name(type), .payload = module->types.voidType()});
        }
        module->types.defineVariant(type, cases);
    }

    // The type of a field or case.
    Type readPart(BodyParser& reader, bool allowsVoid)
    {
        const SourceLocation place = reader.cursor.currentLocation();
        const Type type = reader.readType();
        const TypeKind kind = type.isValid() ? module->types.kind(type) : TypeKind::Bool;
        if (kind == TypeKind::Never || (kind == TypeKind::Void && !allowsVoid))
        {
            reader.cursor.fail(place, "nothing can have this type");
        }
        return type;
    }

    void readEnumerators(BodyParser& reader, Type type)
    {
        TypeTable& types = module->types;
        TokenCursor& input = reader.cursor;
        Type backing = types.intType(32, Signedness::Signed);
        if (input.accept(":"))
        {
            const SourceLocation place = input.currentLocation();
            backing = reader.readType();
            if (backing.isValid() && types.kind(backing) != TypeKind::Int)
            {
                input.fail(place, "an enum consists of integers such as `u8`");
            }
        }
        SmallVector<Enumerator, 16> items;
        SmallVector<Name, 16> names;
        input.expect("{");
        while (!input.hasFailed() && !input.accept("}"))
        {
            const SourceLocation place = input.currentLocation();
            addUnique(input, names);
            const std::uint32_t bits = types.intBits(backing);
            WideInt value =
                items.empty() ? WideInt::zero(bits) : items.back().value + WideInt::one(bits);
            if (input.accept("="))
            {
                const auto written = reader.readConstant(backing);
                if (!written)
                {
                    input.giveUp();
                    break;
                }
                value = *written;
            }
            else if (!items.empty() &&
                     items.back().value == WideInt::largest(bits, types.signedness(backing)))
            {
                input.fail(place, "the value of this name does not fit into the integer");
            }
            if (input.hasFailed() || (!input.isAtSign("}") && !input.expect(",")))
            {
                break;
            }
            items.push({.name = names.back(), .value = value});
        }
        if (!input.hasFailed() && items.empty())
        {
            input.fail(input.currentLocation(), "an enum needs at least one name");
        }
        if (input.hasFailed())
        {
            backing = types.intType(32, Signedness::Signed);
            items.clear();
        }
        types.defineEnum(type, backing, {items.data(), items.size()});
    }

    struct Prefixes
    {
        SymbolInfo info;
        InlineHint inlineHint = InlineHint::None;
        bool isCold = false;
        bool isConst = false;
        bool isThreadLocal = false;
    };

    bool readAttribute(BodyParser& reader, Prefixes& prefixes)
    {
        TokenCursor& input = reader.cursor;
        const SourceLocation place = input.currentLocation();
        const std::string_view word = input.spelling(input.peek());
        input.advance();
        if (word == "@cold")
        {
            prefixes.isCold = true;
        }
        else if (word == "@inline" || word == "@noinline")
        {
            prefixes.inlineHint = word == "@inline" ? InlineHint::Prefer : InlineHint::Never;
        }
        else if (word == "@align")
        {
            prefixes.info.alignment = reader.readAlignment();
        }
        else if (word == "@section")
        {
            input.expect("(");
            if (!input.isAt(TokenKind::Text))
            {
                return input.failExpecting("the name of a section in quotes");
            }
            prefixes.info.section = module->names.intern(input.decode(input.peek()));
            input.advance();
            input.expect(")");
        }
        else
        {
            return input.fail(place, std::format("there is no `{}`", word));
        }
        return !input.hasFailed();
    }

    bool readPrefixes(BodyParser& reader, Prefixes& prefixes)
    {
        TokenCursor& input = reader.cursor;
        SymbolInfo& info = prefixes.info;
        while (!input.hasFailed())
        {
            if (input.isAt(TokenKind::At))
            {
                readAttribute(reader, prefixes);
            }
            else if (input.acceptWord("export"))
            {
                info.linkage = Linkage::Export;
            }
            else if (input.acceptWord("weak"))
            {
                info.linkage = Linkage::Weak;
            }
            else if (input.acceptWord("once"))
            {
                info.linkage = Linkage::Once;
            }
            else if (input.acceptWord("hidden"))
            {
                info.visibility = Visibility::Hidden;
            }
            else if (input.acceptWord("threadlocal"))
            {
                prefixes.isThreadLocal = true;
            }
            else if (input.acceptWord("extern"))
            {
                if (!input.isAt(TokenKind::Text) || input.decode(input.peek()) != "C")
                {
                    return input.failExpecting("`\"C\"`");
                }
                input.advance();
                info.isExtern = true;
                info.linkage = info.linkage == Linkage::Weak ? Linkage::Weak : Linkage::Export;
            }
            else
            {
                prefixes.isConst = input.acceptWord("const");
                return true;
            }
        }
        return false;
    }

    void readSymbol(BodyParser& reader, std::size_t index)
    {
        TokenCursor& input = reader.cursor;
        Declaration& item = declarations[index];
        Prefixes prefixes;
        if (!readPrefixes(reader, prefixes))
        {
            return;
        }
        SymbolInfo& info = prefixes.info;
        const SourceLocation typePlace = input.currentLocation();
        const Type type = reader.readType();
        if (!type.isValid())
        {
            return;
        }
        if (input.expectName("a name") != item.name)
        {
            input.fail(typePlace, "expected a type and a name");
            return;
        }
        info.name = module->names.intern(item.name);
        info.location = item.place;
        if (input.isAtSign("("))
        {
            readFunction(reader, item, prefixes, type);
            return;
        }
        if (prefixes.isCold || prefixes.inlineHint != InlineHint::None)
        {
            input.fail(typePlace, "this attribute is for functions");
            return;
        }
        define(type);
        const TypeKind kind = module->types.kind(type);
        const auto layout = module->typeLayouts.layout(type);
        if (!layout || kind == TypeKind::Void || kind == TypeKind::Never)
        {
            input.fail(typePlace, layout ? "nothing can have this type" : layout.error().message);
            return;
        }
        if (info.isExtern && item.content != 0)
        {
            input.fail(typePlace, "something from elsewhere cannot have a value here");
            return;
        }
        item.symbol = module->addGlobal(info, type);
        Global& global = *module->global(item.symbol);
        global.isConst = prefixes.isConst;
        global.isThreadLocal = prefixes.isThreadLocal;
    }

    void readFunction(BodyParser& reader, Declaration& item, const Prefixes& prefixes,
                      Type returnType)
    {
        TokenCursor& input = reader.cursor;
        const SourceLocation place = input.currentLocation();
        SmallVector<Type, 8> parameters;
        SmallVector<SourceLocation, 8> places;
        SmallVector<std::string_view, 8> names;
        bool isVariadic = false;
        input.expect("(");
        while (!input.accept(")"))
        {
            if (input.accept("..."))
            {
                isVariadic = true;
                if (!input.isAtSign(")"))
                {
                    input.failExpecting("`)`");
                    return;
                }
                continue;
            }
            const SourceLocation typePlace = input.currentLocation();
            parameters.push(readPart(reader, false));
            if (input.hasFailed())
            {
                return;
            }
            define(parameters.back());
            if (const auto layout = module->typeLayouts.layout(parameters.back()); !layout)
            {
                input.fail(typePlace, layout.error().message);
                return;
            }
            places.push(input.currentLocation());
            names.push(input.isAt(TokenKind::Word) ? input.expectName("a name")
                                                   : std::string_view());
            if (input.hasFailed() || (!input.isAtSign(")") && !input.expect(",")))
            {
                return;
            }
        }
        const bool hasBody = item.content != 0;
        if (prefixes.isConst || prefixes.isThreadLocal)
        {
            input.fail(place, "this prefix is for variables");
            return;
        }
        if (hasBody == prefixes.info.isExtern)
        {
            input.fail(item.place, hasBody ? "a function from elsewhere has no body"
                                           : "a function needs a body, unless it is "
                                             "`extern \"C\"`");
            return;
        }
        if (isVariadic && hasBody)
        {
            input.fail(place, "functions with `...` can only be defined elsewhere");
            return;
        }
        define(returnType);
        item.symbol = module->addFunction(
            prefixes.info,
            module->types.function(returnType, parameters, CallingConvention::Blitz, isVariadic));
        Function& function = *module->function(item.symbol);
        function.inlineHint = prefixes.inlineHint;
        function.isCold = prefixes.isCold;
        parameterNames.resize(module->symbolCount());
        parameterNames[item.symbol.index()] = {.names = std::move(names),
                                               .places = std::move(places)};
    }

    void readBody(std::size_t index)
    {
        Declaration& item = declarations[index];
        if (item.body != Progress::Unread || !item.symbol.isValid())
        {
            return;
        }
        item.body = Progress::Reading;
        if (Function* function = module->function(item.symbol))
        {
            const TypeTable& types = module->types;
            const auto parameters = types.members(function->type);
            BodyParser reader =
                readerAt(item.content, function->body, types.element(function->type));
            const ParameterNames& written = parameterNames[item.symbol.index()];
            for (std::size_t position = 0; position < parameters.size(); ++position)
            {
                reader.addParameter(written.names[position], parameters[position],
                                    written.places[position]);
            }
            if (item.content != 0)
            {
                function->body.root = reader.readBlock();
            }
        }
        else if (item.content != 0)
        {
            Global& global = *module->global(item.symbol);
            BodyParser reader = readerAt(item.content, global.body, {});
            const Node value = reader.readInitialValue(global.type);
            global.body.root = value;
            if (!reader.cursor.hasFailed())
            {
                reader.cursor.expect(";");
            }
        }
        item.body = Progress::Done;
    }

    struct ParameterNames
    {
        SmallVector<std::string_view, 8> names;
        SmallVector<SourceLocation, 8> places;
    };

    SmallVector<Token, 0> tokens;
    TokenCursor cursor;
    std::unique_ptr<Module> module;
    Diagnostics& diagnostics;
    std::vector<Declaration> declarations;
    std::vector<ParameterNames> parameterNames; // For each symbol.
    HashMap<Name, std::size_t> byName;
};

} // namespace

std::unique_ptr<Module> parse(const SourceManager& sources, SourceFile file, const Target& target,
                              Diagnostics& diagnostics)
{
    // How deep the text is nested only turns out while reading it.
    std::unique_ptr<Module> module;
    runOnDeepStack([&] { module = ModuleParser(sources, file, target, diagnostics).parse(); });
    return module;
}

} // namespace blitz::hil
