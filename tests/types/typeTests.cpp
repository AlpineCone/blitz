#include "blitz/types/typeLayout.hpp"
#include "blitz/types/typeTable.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <tuple>
#include <vector>

namespace blitz::testing
{
namespace
{

// The tables every test needs.
struct Fixture
{
    explicit Fixture(const Target& target = Target::host()) : layouts(types, DataLayout(target)) {}

    Type define(std::string_view name, std::span<const Type> fields,
                const RecordOptions& options = {})
    {
        const Type type = types.declareStruct(names.intern(name));
        std::vector<Field> list;
        for (const Type field : fields)
        {
            list.push_back({.name = names.intern("field"), .type = field});
        }
        types.defineRecord(type, list, options);
        return type;
    }

    StringInterner names;
    TypeTable types{names};
    TypeLayouts layouts;
    Type u8 = types.intType(8, Signedness::Unsigned);
    Type u16 = types.intType(16, Signedness::Unsigned);
    Type i32 = types.intType(32, Signedness::Signed);
    Type u64 = types.intType(64, Signedness::Unsigned);
    Type f32 = types.floatType(FloatKind::F32);
    Type f64 = types.floatType(FloatKind::F64);
};

const TestCase Sharing("TypeTable: stores equal types once", [](Test& test)
{
    Fixture fixture;
    TypeTable& types = fixture.types;
    test.expect(types.intType(32, Signedness::Signed) == fixture.i32);
    test.expect(types.intType(32, Signedness::Unsigned) != fixture.i32);
    test.expect(types.pointer(fixture.i32) == types.pointer(fixture.i32));
    test.expect(types.pointer(fixture.i32) != types.pointer(fixture.i32, {.isConst = true}));
    test.expect(types.array(4, fixture.i32) != types.vector(4, fixture.i32));
    test.expect(types.tuple(std::array{fixture.i32, fixture.u8}) !=
                types.tuple(std::array{fixture.u8, fixture.i32}));
    const Name name = fixture.names.intern("Same");
    test.expect(types.declareStruct(name) != types.declareStruct(name),
                "each declaration makes its own type");

    const std::size_t before = types.size();
    for (std::uint32_t round = 0; round < 2; ++round)
    {
        for (std::uint32_t bits = 1; bits <= 3000; ++bits)
        {
            test.expectEqual(types.intBits(types.intType(bits, Signedness::Unsigned)), bits);
        }
    }
    test.expectEqual(types.size(), before + 3000 - 4, "u8, u16, u32 and u64 already existed");
});

const TestCase Text("TypeTable: prints types as HIL", [](Test& test)
{
    Fixture fixture;
    TypeTable& types = fixture.types;
    const Type errors = types.declareErrorSet(fixture.names.intern("ParseError"));
    const Type bytes = types.pointer(fixture.u8, {.isConst = true, .isNullable = true});
    const std::array<std::pair<Type, std::string_view>, 13> cases = {{
        {types.pointerInt(Signedness::Unsigned), "usize"},
        {types.intType(5, Signedness::Unsigned), "u5"},
        {types.floatType(FloatKind::BF16), "bf16"},
        {types.pointer(types.array(4, fixture.i32)), "*[4]i32"},
        {types.array(4, types.pointer(fixture.i32)), "[4]*i32"},
        {bytes, "?*const u8"},
        {types.pointer(fixture.f32, {.alignment = 16}), "*align(16) f32"},
        {types.slice(fixture.u8, true), "[]const u8"},
        {types.vector(4, fixture.f32), "<4>f32"},
        {types.vector(4, fixture.f32, true), "<4n>f32"},
        {types.errorResult(errors, types.tuple(std::array{fixture.i32, types.boolType()})),
         "ParseError!(i32, bool)"},
        {types.function(fixture.i32, std::array{bytes}, CallingConvention::C, true),
         "extern \"C\" fn(?*const u8, ...) i32"},
        {types.function(types.neverType(), {}), "fn() never"},
    }};
    for (const auto& [type, expected] : cases)
    {
        test.expectEqual(types.toString(type), expected);
    }
});

// The compiler building this test decides what is right.
template <typename Host>
void compareStruct(Test& test, std::initializer_list<Type> fields, Fixture& fixture,
                   std::initializer_list<std::size_t> offsets)
{
    const Type type = fixture.define("Host", std::span(fields.begin(), fields.size()));
    const Result<MemoryLayout> layout = fixture.layouts.layout(type);
    if (!test.expect(layout.has_value()))
    {
        return;
    }
    test.expectEqual(layout->size, sizeof(Host), "size");
    test.expectEqual(layout->alignment, alignof(Host), "alignment");
    const std::span<const std::uint64_t> parts = *fixture.layouts.partOffsets(type);
    std::size_t index = 0;
    for (const std::size_t offset : offsets)
    {
        test.expectEqual(parts[index++], offset * 8, "offset");
    }
}

const TestCase MatchesC("TypeLayouts: lays out structs like C", [](Test& test)
{
    Fixture fixture;
    const auto& [u8, u16, i32, u64, f32, f64] =
        std::tie(fixture.u8, fixture.u16, fixture.i32, fixture.u64, fixture.f32, fixture.f64);
    struct First
    {
        std::uint8_t a;
        std::uint64_t b;
        std::uint16_t c;
    };
    compareStruct<First>(test, {u8, u64, u16}, fixture,
                         {offsetof(First, a), offsetof(First, b), offsetof(First, c)});
    struct Second
    {
        std::uint8_t a[3];
        First b;
        float c;
        std::uint8_t d;
    };
    const Type first = fixture.define("First", std::array{u8, u64, u16});
    compareStruct<Second>(
        test, {fixture.types.array(3, u8), first, f32, u8}, fixture,
        {offsetof(Second, a), offsetof(Second, b), offsetof(Second, c), offsetof(Second, d)});
    struct Third
    {
        std::uint8_t a;
        double b;
        void* c;
        std::int32_t d;
    };
    compareStruct<Third>(
        test, {u8, f64, fixture.types.pointer(u8), i32}, fixture,
        {offsetof(Third, a), offsetof(Third, b), offsetof(Third, c), offsetof(Third, d)});
});

const TestCase Reordering("TypeLayouts: removes padding on request", [](Test& test)
{
    Fixture fixture;
    const std::array fields = {fixture.u8, fixture.u64, fixture.u8, fixture.i32, fixture.u16};
    const Type sorted = fixture.define("Sorted", fields, {.order = FieldOrder::Smallest});
    test.expect(fixture.layouts.layout(fixture.define("Written", fields)) == MemoryLayout{32, 8});
    test.expect(fixture.layouts.layout(sorted) == MemoryLayout{16, 8});
    const std::span<const std::uint64_t> offsets = *fixture.layouts.partOffsets(sorted);
    test.expect(std::ranges::equal(offsets, std::array{14 * 8, 0, 15 * 8, 8 * 8, 12 * 8}));
});

const TestCase Packing("TypeLayouts: packs fields by the bit", [](Test& test)
{
    Fixture fixture;
    TypeTable& types = fixture.types;
    const std::array fields = {types.intType(5, Signedness::Unsigned), types.boolType(),
                               types.intType(11, Signedness::Signed), fixture.f32};
    const Type packed = fixture.define("Packed", fields, {.order = FieldOrder::Packed});
    test.expect(fixture.layouts.layout(packed) == MemoryLayout{7, 1});
    test.expect(std::ranges::equal(*fixture.layouts.partOffsets(packed), std::array{0, 5, 6, 17}));
    const Type aligned =
        fixture.define("Aligned", fields, {.order = FieldOrder::Packed, .alignment = 4});
    test.expect(fixture.layouts.layout(aligned) == MemoryLayout{8, 4});
});

const TestCase Composite("TypeLayouts: lays out the other composite types", [](Test& test)
{
    Fixture fixture(*Target::parse("x86_64-linux"));
    TypeTable& types = fixture.types;
    TypeLayouts& layouts = fixture.layouts;
    const auto name = [&](std::string_view text) { return fixture.names.intern(text); };

    test.expect(layouts.layout(types.slice(fixture.u8)) == MemoryLayout{16, 8});
    test.expect(layouts.layout(types.vector(4, fixture.f32)) == MemoryLayout{16, 16});
    test.expect(layouts.layout(types.vector(3, fixture.f32)) == MemoryLayout{16, 16});
    test.expect(layouts.layout(types.vector(8, types.boolType())) == MemoryLayout{1, 1});
    test.expect(layouts.layout(types.vector(64, fixture.f64)) == MemoryLayout{512, 64});
    test.expect(layouts.layout(types.rawBytes(7)) == MemoryLayout{7, 1});
    test.expect(layouts.layout(types.function(types.voidType(), {})) == MemoryLayout{8, 8});

    const Type overlay = types.declareUnion(name("Overlay"));
    types.defineRecord(overlay, std::array{Field{name("a"), types.array(9, fixture.u8)},
                                           Field{name("b"), fixture.i32}});
    test.expect(layouts.layout(overlay) == MemoryLayout{12, 4});

    const Type color = types.declareEnum(name("Color"));
    types.defineEnum(color, fixture.u8, std::array{Enumerator{name("red"), WideInt(8, 1)}});
    test.expect(layouts.layout(color) == MemoryLayout{1, 1});

    const Type shape = types.declareVariant(name("Shape"));
    types.defineVariant(shape, std::array{VariantCase{name("circle"), fixture.f32},
                                          VariantCase{name("square"), types.array(3, fixture.f32)},
                                          VariantCase{name("empty"), types.voidType()}});
    test.expect(layouts.layout(shape) == MemoryLayout{16, 4});
    test.expect(std::ranges::equal(*layouts.partOffsets(shape), std::array{12 * 8, 0}));

    const Type errors = types.declareErrorSet(name("Problem"));
    test.expect(layouts.layout(types.errorResult(errors, fixture.u64)) == MemoryLayout{16, 8});
    test.expect(layouts.layout(types.errorResult(errors, types.voidType())) == MemoryLayout{4, 4});
});

const TestCase Recursion("TypeLayouts: handles types that refer to themselves", [](Test& test)
{
    Fixture fixture(*Target::parse("aarch64-linux"));
    TypeTable& types = fixture.types;
    const Name next = fixture.names.intern("next");

    const Type node = types.declareStruct(fixture.names.intern("Node"));
    test.expectEqual(fixture.layouts.layout(node).error().message,
                     "type 'Node' is declared but not defined");
    types.defineRecord(node, std::array{Field{next, types.pointer(node, {.isNullable = true})},
                                        Field{next, fixture.i32}});
    test.expect(fixture.layouts.layout(node) == MemoryLayout{16, 8}, "a pointer breaks the cycle");

    const Type endless = types.declareStruct(fixture.names.intern("Endless"));
    types.defineRecord(endless, std::array{Field{next, types.array(2, endless)}});
    test.expectEqual(fixture.layouts.layout(endless).error().message,
                     "type 'Endless' contains itself");
});

const TestCase TooLarge("TypeLayouts: rejects types that cannot exist", [](Test& test)
{
    Fixture fixture(*Target::parse("wasm32-wasi"));
    TypeTable& types = fixture.types;
    const std::uint64_t huge = std::uint64_t{1} << 40;
    const Type half = types.array(std::uint64_t{1} << 30, fixture.u8);
    test.expect(fixture.layouts.layout(half).has_value());
    for (const Type type :
         {types.array(huge, fixture.u64), types.array(~std::uint64_t{0}, fixture.u64),
          types.vector(huge, fixture.u8), types.rawBytes(huge),
          fixture.define("Pair", std::array{half, half}), types.vector(4, fixture.f32, true)})
    {
        test.expect(!fixture.layouts.layout(type), types.toString(type));
    }
    test.expect(fixture.layouts.layout(types.pointer(fixture.u8)) == MemoryLayout{4, 4});
});

} // namespace
} // namespace blitz::testing
