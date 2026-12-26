#include "blitz/driver/jit.hpp"

#include "blitz/codegen/compile.hpp"
#include "blitz/hil/lower.hpp"
#include "link/memoryImage.hpp"

#include <cstdint>
#include <format>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace blitz
{
namespace
{

void* pointerTo(std::uint64_t address)
{
    // NOLINTNEXTLINE(performance-no-int-to-ptr): the loader works with numbers.
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(address));
}

// Finds something in the libraries of this process.
void* findInProcess(const std::string& name)
{
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA(nullptr), name.c_str()));
#else
    return dlsym(RTLD_DEFAULT, name.c_str());
#endif
}

} // namespace

struct Jit::State
{
    JitOptions options;
    std::unordered_map<std::string, std::uint64_t> addresses = {}; // Of everything known.
    std::vector<link::MemoryImage> images = {};
};

Jit::Jit(const JitOptions& options) : state(std::make_unique<State>(State{.options = options})) {}

Jit::~Jit() = default;

void Jit::define(std::string_view name, const void* address)
{
    state->addresses.insert_or_assign(std::string(name), reinterpret_cast<std::uintptr_t>(address));
}

bool Jit::add(const lil::Module& module, Diagnostics& diagnostics)
{
    const Target host = Target::host();
    const Target& target = module.target();
    if (target.arch != host.arch || target.os != host.os)
    {
        diagnostics.error({}, std::format("this module is for {}, but this machine is {}",
                                          target.toString(), host.toString()));
        return false;
    }
    const std::optional<object::Object> object = codegen::compile(
        module, diagnostics,
        {.features = state->options.features ? state->options.features : CpuFeatures::host(),
         .executor = state->options.executor});
    if (!object)
    {
        return false;
    }
    const auto findSymbol = [&](std::string_view name) -> std::optional<std::uint64_t>
    {
        const std::string key(name);
        if (const auto known = state->addresses.find(key); known != state->addresses.end())
        {
            return known->second;
        }
        void* const found = state->options.canUseProcess ? findInProcess(key) : nullptr;
        return found != nullptr ? std::optional(reinterpret_cast<std::uintptr_t>(found))
                                : std::nullopt;
    };
    std::optional<link::MemoryImage> image = link::loadIntoMemory(*object, findSymbol, diagnostics);
    if (!image)
    {
        return false;
    }
    for (const auto& [name, address] : image->symbols)
    {
        state->addresses.insert_or_assign(name, address);
    }
    state->images.push_back(std::move(*image));
    return true;
}

bool Jit::add(const hil::Module& module, Diagnostics& diagnostics)
{
    const std::unique_ptr<lil::Module> lowered = hil::verifyAndLower(module, diagnostics);
    return lowered != nullptr && add(*lowered, diagnostics);
}

void* Jit::find(std::string_view name) const
{
    const auto known = state->addresses.find(std::string(name));
    return known != state->addresses.end() ? pointerTo(known->second) : nullptr;
}

} // namespace blitz
