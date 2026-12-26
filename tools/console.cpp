#include "console.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <system_error>

namespace blitz
{

void write(std::FILE* stream, std::string_view text)
{
    std::fwrite(text.data(), 1, text.size(), stream);
}

int fail(std::string_view message)
{
    write(stderr, std::format("error: {}\n", message));
    return 1;
}

bool writeFile(const std::string& path, std::span<const std::uint8_t> content, bool isProgram)
{
    std::error_code error;
    // A running program keeps the old file.
    if (std::filesystem::is_regular_file(path, error))
    {
        std::filesystem::remove(path, error);
    }
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(content.data()),
                 static_cast<std::streamsize>(content.size()));
    stream.close();
    if (!stream)
    {
        fail(std::format("cannot write {}", path));
        return false;
    }
    if (isProgram)
    {
        using std::filesystem::perms;
        std::filesystem::permissions(path,
                                     perms::owner_exec | perms::group_exec | perms::others_exec,
                                     std::filesystem::perm_options::add, error);
        if (error && std::filesystem::is_regular_file(path))
        {
            fail(std::format("cannot make {} executable", path));
            return false;
        }
    }
    return true;
}

} // namespace blitz
