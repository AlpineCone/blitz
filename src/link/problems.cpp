#include "link/problems.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace blitz::link
{

void Problems::add(std::uint32_t file, std::uint64_t position, std::string message)
{
    const std::scoped_lock lock(mutex);
    problems.push_back({file, position, std::move(message)});
    hasAny.store(true, std::memory_order_relaxed);
}

void Problems::addMissing(std::string_view symbol, std::uint32_t file, std::uint64_t position,
                          std::string user)
{
    const std::scoped_lock lock(mutex);
    hasAny.store(true, std::memory_order_relaxed);
    const auto known = missing.find(symbol);
    if (known == missing.end())
    {
        missing.emplace(symbol, Missing{file, position, std::move(user)});
    }
    else if (std::pair(file, position) < std::pair(known->second.file, known->second.position))
    {
        known->second = {file, position, std::move(user)};
    }
}

void Problems::report(Diagnostics& diagnostics)
{
    for (const auto& [symbol, use] : missing)
    {
        problems.push_back({use.file, use.position,
                            std::format("nothing defines `{}`, which {} uses", symbol, use.user)});
    }
    missing.clear();
    constexpr std::size_t mostReported = 50;
    std::ranges::sort(problems);
    for (std::size_t index = 0; index < std::min(problems.size(), mostReported); ++index)
    {
        diagnostics.error({}, std::move(problems[index].message));
    }
    if (problems.size() > mostReported)
    {
        diagnostics.error({}, std::format("{} more problems", problems.size() - mostReported));
    }
    problems.clear();
}

} // namespace blitz::link
