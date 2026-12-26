#include "native/nativeProgram.hpp"

#include "blitz/lil/builder.hpp"
#include "blitz/lil/interpreter.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>

#if defined(__x86_64__) && defined(__linux__)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace blitz::testing
{

using namespace lil;

void addMain(Module& module, std::span<const TestCall> calls)
{
    std::uint64_t resultCount = 0;
    for (const TestCall& call : calls)
    {
        resultCount += module.function(call.function)->signature().results.size();
    }
    const Type word = Type::integer(64);
    const Symbol results = module.addGlobal("nativeTestResults", {.zeroTail = resultCount * 8 + 8});
    module.info(results).alignment = 8;
    Symbol systemCall = module.find("__blitz_syscall");
    if (!systemCall.isValid())
    {
        Signature signature{.results = {word}};
        for (std::size_t index = 0; index < 7; ++index)
        {
            signature.parameters.push({.type = word});
        }
        systemCall = module.addFunction("__blitz_syscall", signature, Linkage::Export).symbol();
    }

    Function& main = module.addFunction("main", {.results = {Type::integer(32)}}, Linkage::Export);
    Builder builder(main, main.addEntry());
    std::int64_t offset = 0;
    for (const TestCall& call : calls)
    {
        const Signature& signature = module.function(call.function)->signature();
        SmallVector<Value, 8> arguments;
        for (std::size_t index = 0; index < call.arguments.size(); ++index)
        {
            const Type type = signature.parameters[index].type;
            const std::uint64_t bits = call.arguments[index];
            const Type integer = Type::integer(type.elementBits(64));
            const WideInt value(integer.intWidth(), {&bits, 1});
            arguments.push(
                type.isFloat()
                    ? main.floatConstant(type, FloatValue::fromBits(type.floatKind(), value))
                : type.isPointer()
                    ? builder.convert(Opcode::PtrFromInt, type, main.intConstant(integer, value))
                    : main.intConstant(integer, value));
        }
        for (Value result : builder.call(call.function, arguments))
        {
            const Type type = main.type(result);
            if (type.isFloat())
            {
                const Value isNan = builder.compare(FloatPredicate::Unordered, result, result);
                const FloatValue nan = FloatValue::quietNan(type.floatKind());
                result = builder.select(isNan, main.floatConstant(type, nan), result);
            }
            builder.store(
                result, builder.pointerAdd(main.address(results), main.intConstant(word, offset)));
            offset += 8;
        }
    }
    const Value address = builder.convert(Opcode::PtrExpose, word, main.address(results));
    const auto number = [&](std::int64_t value) { return main.intConstant(word, value); };
    const std::vector<Value> arguments = {number(1), number(1), address,  number(offset),
                                          number(0), number(0), number(0)};
    builder.call(systemCall, arguments);
    builder.ret({main.intConstant(Type::integer(32), 0)});
}

RunResult interpret(const Module& module)
{
    RunResult result;
    Interpreter interpreter(module);
    interpreter.provide("__blitz_syscall",
                        [&](Interpreter& self, std::span<const RuntimeValue> arguments)
    {
        HostResult answer;
        const std::uint64_t size = arguments[3].scalar().bits.toUnsigned().value_or(0);
        const Scalar address{.bits = arguments[2].scalar().bits, .origin = ExposedOrigin};
        const auto bytes = self.memory().readBytes(address, size);
        if (!bytes)
        {
            answer.undefined = bytes.error().message;
            return answer;
        }
        result.output.append(bytes->begin(), bytes->end());
        answer.values.push(arguments[3]);
        return answer;
    });
    const Outcome outcome = interpreter.call(module.find("main"), {});
    switch (outcome.kind)
    {
    case OutcomeKind::Returned:
        result.end =
            std::format("exit {}", outcome.values[0].scalar().bits.toUnsigned().value_or(0));
        break;
    case OutcomeKind::Trapped:
        result.end = "signal 4";
        break;
    default:
        result.end = outcome.message;
        break;
    }
    return result;
}

RunResult runNative([[maybe_unused]] std::span<const std::uint8_t> executable)
{
#if defined(__x86_64__) && defined(__linux__)
    const std::string path = std::filesystem::temp_directory_path() /
                             std::format("blitzNative{}", static_cast<int>(::getpid()));
    {
        std::ofstream stream(path, std::ios::binary);
        std::ranges::copy(executable, std::ostreambuf_iterator<char>(stream));
    }
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    RunResult result;
    // `exec` makes the shell become the program, so that the status is its own. The limit stops
    // a program that never ends.
    std::FILE* const pipe = ::popen(std::format("ulimit -t 1; exec {}", path).c_str(), "r");
    if (pipe == nullptr)
    {
        return {.end = "cannot start the program"};
    }
    char buffer[4096];
    for (std::size_t count = 0; (count = std::fread(buffer, 1, sizeof(buffer), pipe)) != 0;)
    {
        result.output.append(buffer, count);
    }
    const int status = ::pclose(pipe);
    result.end = WIFSIGNALED(status) ? std::format("signal {}", WTERMSIG(status))
                                     : std::format("exit {}", WEXITSTATUS(status));
    std::filesystem::remove(path);
    return result;
#else
    return {.end = "this machine cannot run the program"};
#endif
}

std::vector<std::optional<CpuFeatures>> testedFeatures()
{
    std::vector<std::optional<CpuFeatures>> features = {std::nullopt};
    if (CanRunNative)
    {
        features.emplace_back(CpuFeatures::host());
    }
    return features;
}

} // namespace blitz::testing
