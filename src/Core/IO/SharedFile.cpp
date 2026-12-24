#include "War3MapCore/IO/SharedFile.h"

#include <windows.h>

#include <algorithm>

namespace War3Map::IO {

void SharedFile::Close::operator()(void* handle) const noexcept { CloseHandle(handle); }

SharedFile::SharedFile(const std::filesystem::path& path) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) handle_.reset(handle);
}

std::optional<std::uint64_t> SharedFile::Size() const noexcept {
    LARGE_INTEGER size{};
    if (!handle_ || !GetFileSizeEx(handle_.get(), &size)) return std::nullopt;
    return static_cast<std::uint64_t>(size.QuadPart);
}

std::size_t SharedFile::Read(std::uint64_t offset, std::span<char> bytes) const noexcept {
    constexpr std::size_t kMost = 1u << 30; // ReadFile 一次读的字节数只有 32 位
    std::size_t done = 0;
    while (handle_ && done < bytes.size()) {
        OVERLAPPED from{};
        from.Offset = static_cast<DWORD>(offset + done);
        from.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
        DWORD read = 0;
        if (!ReadFile(handle_.get(), bytes.data() + done, static_cast<DWORD>((std::min)(bytes.size() - done, kMost)), &read, &from) || !read) break;
        done += read;
    }
    return done;
}

} // namespace War3Map::IO
