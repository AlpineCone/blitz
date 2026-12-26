#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/target/cpuFeatures.hpp"

#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>

namespace blitz::hil
{
class Module;
} // namespace blitz::hil

namespace blitz::lil
{
class Module;
} // namespace blitz::lil

namespace blitz
{

struct JitOptions
{
    // The processor features that the code may use. Without them, it uses all that this
    // processor has.
    std::optional<CpuFeatures> features = {};
    // Whether the code may call every function that this process has loaded, such as those of
    // the C library.
    bool canUseProcess = true;
    // Runs the work on several threads.
    Executor* executor = nullptr;
};

// Compiles modules to machine code and runs them inside of this process. Each module can use
// what the ones before it export. Everything stays in memory as long as this object lives.
class Jit
{
public:
    explicit Jit(const JitOptions& options = {});
    Jit(const Jit&) = delete;
    Jit& operator=(const Jit&) = delete;
    ~Jit();

    // Makes a variable or function of this process known to modules that are added later.
    void define(std::string_view name, const void* address);

    template <typename Signature>
        requires std::is_function_v<Signature>
    void define(std::string_view name, Signature* function)
    {
        define(name, reinterpret_cast<const void*>(function));
    }

    // Both need a module for this machine, and return whether it is ready to run. The first one
    // needs a valid module, and the second one checks it.
    [[nodiscard]] bool add(const lil::Module& module, Diagnostics& diagnostics);
    [[nodiscard]] bool add(const hil::Module& module, Diagnostics& diagnostics);

    // The address of something that a module exports, or null.
    [[nodiscard]] void* find(std::string_view name) const;

    // Such as `jit.function<int(int)>("twice")`. Null if there is none. The signature has to be
    // the one that C uses for the function.
    template <typename Signature>
        requires std::is_function_v<Signature>
    [[nodiscard]] Signature* function(std::string_view name) const
    {
        return reinterpret_cast<Signature*>(find(name));
    }

private:
    struct State;

    std::unique_ptr<State> state;
};

} // namespace blitz
