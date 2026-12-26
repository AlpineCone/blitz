#include "base/mappedFile.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace blitz
{

std::optional<MappedFile> MappedFile::open(const std::string& path)
{
    MappedFile file;
#ifndef _WIN32
    const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0)
    {
        return std::nullopt;
    }
    struct stat status = {};
    if (::fstat(descriptor, &status) != 0 || S_ISDIR(status.st_mode))
    {
        ::close(descriptor);
        return std::nullopt;
    }
    const auto size = static_cast<std::size_t>(status.st_size);
    void* const start = size != 0 && S_ISREG(status.st_mode)
                            ? ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, descriptor, 0)
                            : MAP_FAILED;
    ::close(descriptor);
    if (start != MAP_FAILED)
    {
        file.content = {static_cast<const std::uint8_t*>(start), size};
        return file;
    }
#endif
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return std::nullopt;
    }
    file.copy.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    file.content = file.copy;
    return file;
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : content(std::exchange(other.content, {})), copy(std::move(other.copy))
{}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept
{
    std::swap(content, other.content);
    std::swap(copy, other.copy);
    return *this;
}

MappedFile::~MappedFile()
{
#ifndef _WIN32
    if (copy.empty() && !content.empty())
    {
        ::munmap(const_cast<std::uint8_t*>(content.data()), content.size());
    }
#endif
}

std::optional<MappedOutput> MappedOutput::create(const std::string& path, std::uint64_t size)
{
    MappedOutput output;
    output.path = path;
    std::error_code error;
    const std::filesystem::file_status status = std::filesystem::status(path, error);
    const bool isSpecial =
        std::filesystem::exists(status) && !std::filesystem::is_regular_file(status);
#ifndef _WIN32
    if (!isSpecial && size != 0)
    {
        const std::string temporary = std::format("{}.{}.part", path, ::getpid());
        const int descriptor =
            ::open(temporary.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (descriptor < 0)
        {
            return std::nullopt;
        }
        output.temporaryPath = temporary;
        void* const start =
            ::ftruncate(descriptor, static_cast<off_t>(size)) == 0
                ? ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0)
                : MAP_FAILED;
        ::close(descriptor);
        if (start != MAP_FAILED)
        {
            output.content = {static_cast<std::uint8_t*>(start), size};
            return output;
        }
    }
#endif
    // Devices such as `/dev/null` stay where they are.
    if (!isSpecial && output.temporaryPath.empty())
    {
        output.temporaryPath = path + ".part";
    }
    output.copy.resize(size);
    output.content = output.copy;
    return output;
}

MappedOutput::MappedOutput(MappedOutput&& other) noexcept
    : content(std::exchange(other.content, {})), copy(std::move(other.copy)),
      path(std::move(other.path)), temporaryPath(std::exchange(other.temporaryPath, {}))
{}

MappedOutput& MappedOutput::operator=(MappedOutput&& other) noexcept
{
    std::swap(content, other.content);
    std::swap(copy, other.copy);
    std::swap(path, other.path);
    std::swap(temporaryPath, other.temporaryPath);
    return *this;
}

MappedOutput::~MappedOutput()
{
    release();
    if (!temporaryPath.empty())
    {
        std::error_code error;
        std::filesystem::remove(temporaryPath, error);
    }
}

void MappedOutput::release()
{
#ifndef _WIN32
    if (copy.empty() && !content.empty())
    {
        ::munmap(content.data(), content.size());
    }
#endif
    content = {};
}

bool MappedOutput::finish(bool isProgram)
{
    const std::string& place = temporaryPath.empty() ? path : temporaryPath;
    if (!copy.empty())
    {
        std::ofstream stream(place, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(copy.data()),
                     static_cast<std::streamsize>(copy.size()));
        stream.close();
        if (!stream)
        {
            return false;
        }
    }
    release();
    if (temporaryPath.empty())
    {
        return true;
    }
    std::error_code error;
#ifndef _WIN32
    if (isProgram)
    {
        // As compilers do, everyone who can read the file may also run it.
        struct stat status = {};
        if (::stat(temporaryPath.c_str(), &status) != 0 ||
            ::chmod(temporaryPath.c_str(), status.st_mode | (status.st_mode & 0444) >> 2) != 0)
        {
            return false;
        }
    }
#else
    static_cast<void>(isProgram);
#endif
    std::filesystem::rename(temporaryPath, path, error);
    if (!error)
    {
        temporaryPath.clear();
    }
    return !error;
}

} // namespace blitz
