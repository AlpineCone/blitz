// Passes integers wider than 64 bits, vectors and the less common floats between LIL and C++, to
// check that both agree on where they go.

#include "blitz/driver/jit.hpp"
#include "blitz/lil/builder.hpp"
#include "blitz/lil/module.hpp"
#include "support/test.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace blitz::testing
{
namespace
{

using lil::Type;

__extension__ using Int128 = __int128;
__extension__ using Quad = __float128;

template <typename Lane, std::size_t size>
using Vector __attribute__((vector_size(size))) = Lane;

// Two of each type fit in the registers, some more follow after others have used them up, and the
// rest is on the stack. The numbers and the double are where a mistake would move them.
template <typename T>
using Receiver = T(std::int64_t, T, T, double, std::int32_t, T, T, T, T, std::int64_t, T, T, T, T,
                   std::int64_t);

template <typename T>
using Relay = T(Receiver<T>*, std::int64_t, T, T, double, std::int32_t, T, T, T, T, std::int64_t, T,
                T, T, T, std::int64_t);

constexpr std::size_t ValueCount = 10;

// Shorter than all of the value, since padding can hold anything.
template <typename T>
struct Sample
{
    static T make(std::uint64_t seed)
    {
        T value{};
        if constexpr (requires { value[0] = value[1]; })
        {
            for (std::size_t lane = 0; lane < sizeof(T) / sizeof(value[0]); ++lane)
            {
                value[lane] = static_cast<std::remove_reference_t<decltype(value[0])>>(
                    seed * 31 + lane * 7 + 1);
            }
        }
        else if constexpr (static_cast<T>(0.5) != static_cast<T>(0))
        {
            value = static_cast<T>(static_cast<double>(seed) + 0.25);
        }
        else
        {
            for (std::size_t bits = 0; bits < sizeof(T) * 8 - 64; bits += 32)
            {
                value =
                    static_cast<T>(value * (T{1} << 32) + static_cast<T>(seed * 0x1234567 + bits));
            }
            value = seed % 2 == 0 ? value : -value;
        }
        return value;
    }

    static bool isEqual(T left, T right)
    {
        if constexpr (requires { left[0] = left[1]; })
        {
            for (std::size_t lane = 0; lane < sizeof(T) / sizeof(left[0]); ++lane)
            {
                if (left[lane] != right[lane])
                {
                    return false;
                }
            }
            return true;
        }
        else
        {
            return left == right;
        }
    }
};

template <typename T>
struct Received
{
    std::array<T, ValueCount> values;
    std::int64_t numbers[4];
    double fraction;
};

template <typename T>
Received<T> LastReceived;

template <typename T>
T receive(std::int64_t first, T a, T b, double fraction, std::int32_t second, T c, T d, T e, T f,
          std::int64_t third, T g, T h, T i, T j, std::int64_t fourth)
{
    LastReceived<T> = {{a, b, c, d, e, f, g, h, i, j}, {first, second, third, fourth}, fraction};
    return h;
}

// Passes the values on in the opposite order.
std::unique_ptr<lil::Module> makeRelay(Type type)
{
    auto module = std::make_unique<lil::Module>(Target::host());
    lil::Signature receiver;
    const Type word = Type::integer(64);
    const Type kinds[] = {word,
                          type,
                          type,
                          Type::floatingPoint(FloatKind::F64),
                          Type::integer(32),
                          type,
                          type,
                          type,
                          type,
                          word,
                          type,
                          type,
                          type,
                          type,
                          word};
    for (const Type kind : kinds)
    {
        receiver.parameters.push({.type = kind});
    }
    receiver.results.push(type);
    lil::Signature relay;
    relay.parameters.push({.type = Type::pointer()});
    relay.parameters.append(receiver.parameters);
    relay.results = receiver.results;
    lil::Function& function = module->addFunction("relay", relay, lil::Linkage::Export);
    lil::Builder builder(function, function.addEntry());
    const std::span<const lil::Value> parameters = function.parameters(builder.block());
    std::vector<lil::Value> values;
    for (const lil::Value parameter : parameters)
    {
        if (function.type(parameter) == type)
        {
            values.push_back(parameter);
        }
    }
    std::vector<lil::Value> arguments;
    for (std::size_t index = 0; index < std::size(kinds); ++index)
    {
        lil::Value argument = parameters[index + 1];
        if (kinds[index] == type)
        {
            argument = values.back();
            values.pop_back();
        }
        arguments.push_back(argument);
    }
    builder.ret({builder.callIndirect(parameters[0], receiver, arguments)[0]});
    return module;
}

template <typename T>
void check(Test& test, Type type, std::string_view name)
{
    for (const bool usesAllFeatures : {false, true})
    {
        const JitOptions options{.features = usesAllFeatures ? std::optional<CpuFeatures>()
                                                             : CpuFeatures(Target::host().arch)};
        Jit jit(options);
        Diagnostics diagnostics;
        const bool isReady = jit.add(*makeRelay(type), diagnostics);
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            test.expect(false, std::format("{}: {}", name, diagnostic.message));
        }
        if (!isReady)
        {
            continue;
        }
        std::array<T, ValueCount> v;
        for (std::size_t index = 0; index < ValueCount; ++index)
        {
            v[index] = Sample<T>::make(index + 3);
        }
        const T result =
            jit.function<Relay<T>>("relay")(&receive<T>, 1, v[0], v[1], 2.5, -2, v[2], v[3], v[4],
                                            v[5], 3, v[6], v[7], v[8], v[9], 4);
        const Received<T>& received = LastReceived<T>;
        for (std::size_t index = 0; index < ValueCount; ++index)
        {
            test.expect(Sample<T>::isEqual(received.values[index], v[ValueCount - 1 - index]),
                        std::format("{}: value {}", name, index));
        }
        test.expect(Sample<T>::isEqual(result, v[2]), std::format("{}: the result", name));
        const std::int64_t numbers[] = {1, -2, 3, 4};
        test.expect(std::ranges::equal(received.numbers, numbers) && received.fraction == 2.5,
                    std::format("{}: the numbers in between", name));
    }
}

const TestCase Scalars("Native: C++ gets wide numbers where it expects them", [](Test& test)
{
    check<Int128>(test, Type::integer(128), "i128");
    check<_Float16>(test, Type::floatingPoint(FloatKind::F16), "f16");
    check<long double>(test, Type::floatingPoint(FloatKind::F80), "f80");
    check<Quad>(test, Type::floatingPoint(FloatKind::F128), "f128");
#ifdef __clang__
    check<_BitInt(65)>(test, Type::integer(65), "i65");
    check<_BitInt(100)>(test, Type::integer(100), "i100");
    check<_BitInt(200)>(test, Type::integer(200), "i200");
    check<_BitInt(256)>(test, Type::integer(256), "i256");
#endif
});

template <typename Lane>
void checkVectors(Test& test, Type lane, std::string_view name)
{
    const auto type = [&](std::size_t size)
    { return Type::vector(lane, static_cast<std::uint32_t>(size / sizeof(Lane))); };
#ifndef __clang__
    // Clang returns a vector with one `double` in a register, unlike GCC and the document that
    // describes the convention.
    check<Vector<Lane, 8>>(test, type(8), std::format("8 bytes of {}", name));
#else
    if (sizeof(Lane) < 8 || lane.isInt())
    {
        check<Vector<Lane, 8>>(test, type(8), std::format("8 bytes of {}", name));
    }
#endif
    check<Vector<Lane, 16>>(test, type(16), std::format("16 bytes of {}", name));
#if !defined(__AVX__) && !defined(__clang__)
    // With AVX, C++ passes these in registers that LIL does not use yet. Without it, Clang
    // returns them in two registers.
    check<Vector<Lane, 32>>(test, type(32), std::format("32 bytes of {}", name));
    check<Vector<Lane, 64>>(test, type(64), std::format("64 bytes of {}", name));
#endif
}

const TestCase Vectors("Native: C++ gets vectors where it expects them", [](Test& test)
{
    checkVectors<std::int8_t>(test, Type::integer(8), "i8");
    checkVectors<std::int16_t>(test, Type::integer(16), "i16");
    checkVectors<std::int32_t>(test, Type::integer(32), "i32");
    checkVectors<std::int64_t>(test, Type::integer(64), "i64");
    checkVectors<float>(test, Type::floatingPoint(FloatKind::F32), "f32");
    checkVectors<double>(test, Type::floatingPoint(FloatKind::F64), "f64");
});

} // namespace
} // namespace blitz::testing
