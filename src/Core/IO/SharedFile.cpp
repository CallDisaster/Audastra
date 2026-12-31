#include "War3MapCore/IO/SharedFile.h"

#include <windows.h>

#include <algorithm>
#include <string>
#include <thread>

namespace War3Map::IO {
namespace {

std::size_t ReadAt(void* handle, std::uint64_t offset, std::span<char> bytes) noexcept {
    constexpr std::size_t kMost = 1u << 30; // ReadFile 一次读的字节数只有 32 位
    std::size_t done = 0;
    while (handle && done < bytes.size()) {
        OVERLAPPED from{};
        from.Offset = static_cast<DWORD>(offset + done);
        from.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
        DWORD read = 0;
        if (!ReadFile(handle, bytes.data() + done, static_cast<DWORD>((std::min)(bytes.size() - done, kMost)), &read, &from) || !read) break;
        done += read;
    }
    return done;
}

} // namespace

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
    return ReadAt(handle_.get(), offset, bytes);
}

std::optional<FileStamp> StampOf(void* handle) noexcept {
    FILE_BASIC_INFO times{};
    FILE_STANDARD_INFO size{};
    if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &times, sizeof(times))
        || !GetFileInformationByHandleEx(handle, FileStandardInfo, &size, sizeof(size))) return std::nullopt;
    return FileStamp{size.EndOfFile.QuadPart, times.LastWriteTime.QuadPart, times.ChangeTime.QuadPart};
}

bool MeansNoFile(unsigned long error) noexcept {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_NOT_READY || error == ERROR_INVALID_DRIVE
        || error == ERROR_BAD_NETPATH || error == ERROR_BAD_NET_NAME;
}

std::optional<FileGlance> GlanceAt(const std::filesystem::path& path) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return MeansNoFile(GetLastError()) ? std::optional(FileGlance{}) : std::nullopt;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return FileGlance{};
    const auto whole = [](DWORD high, DWORD low) { return static_cast<std::int64_t>((std::uint64_t{high} << 32) | low); };
    return FileGlance{true, whole(data.nFileSizeHigh, data.nFileSizeLow), whole(data.ftLastWriteTime.dwHighDateTime, data.ftLastWriteTime.dwLowDateTime)};
}

Result<WholeFile> ReadWholeFile(void* handle, std::uint64_t maximumBytes, std::chrono::milliseconds patience) {
    const auto fail = [](std::string code, std::string message) {
        return Result<WholeFile>::Failure("IO", std::move(code), std::move(message));
    };
    const auto until = std::chrono::steady_clock::now() + patience;
    for (;;) {
        const auto before = StampOf(handle);
        if (!before) return fail("FILE_READ_FAILED", "读不到文件的大小和时间。");
        if (static_cast<std::uint64_t>(before->size) > maximumBytes) return fail("FILE_TOO_LARGE", "文件太大：" + std::to_string(before->size) + " 字节。");
        auto bytes = std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(before->size));
        const auto read = ReadAt(handle, 0, {reinterpret_cast<char*>(bytes->data()), bytes->size()});
        const auto error = GetLastError();
        if (StampOf(handle) == before) {
            if (read != bytes->size()) return fail("FILE_READ_FAILED", "文件读不完整（Windows 错误 " + std::to_string(error) + "）。");
            return Result<WholeFile>::Success({std::move(bytes), *before});
        }
        if (std::chrono::steady_clock::now() >= until) return fail("FILE_BEING_WRITTEN", "别的程序正在写这个文件，等它写完再试。");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

} // namespace War3Map::IO
