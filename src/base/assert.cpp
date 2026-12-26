#include "blitz/base/assert.hpp"

#include <cstdio>
#include <cstdlib>

namespace blitz
{

void fatalError(std::string_view message, std::source_location where)
{
    std::fprintf(stderr, "blitz: fatal error: %.*s\n  at %s:%u in %s\n",
                 static_cast<int>(message.size()), message.data(), where.file_name(),
                 static_cast<unsigned>(where.line()), where.function_name());
    std::fflush(stderr);
    std::abort();
}

} // namespace blitz
