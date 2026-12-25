#include "War3MapCore/Services/MapTestCopyRegistry.h"

#include "War3MapCore/IO/FileBytes.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace War3Map::Services {
namespace {
constexpr std::string_view kHeader = "audastra-map-test-copies 1";
constexpr std::string_view kExtension = ".copies";
constexpr std::size_t kMaximumRegistrations = 1024, kMaximumEntries = 1024, kMaximumBytes = 1024 * 1024;

Status Fail(std::string code, std::string message) {
    return Status::Failure("Map.Test", std::move(code), std::move(message));
}
std::filesystem::path FromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
bool ValidRun(std::string_view run) {
    return !run.empty() && run.size() <= 64 && std::all_of(run.begin(), run.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'; });
}
std::filesystem::path RegistrationPath(const std::filesystem::path& directory, std::string_view run) {
    return directory / FromUtf8(std::string(run) + std::string(kExtension));
}
std::wstring Lower(std::wstring text) {
    for (auto& c : text) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return text;
}
bool SamePath(const std::filesystem::path& a, const std::filesystem::path& b) {
    return Lower(a.lexically_normal().generic_wstring()) == Lower(b.lexically_normal().generic_wstring());
}
// 只认测试流程自己建的两种目录，登记文件被改过也不能指向别处。
bool OwnedRoot(const std::filesystem::path& root, const std::filesystem::path& directory, std::string_view run) {
    if (!root.is_absolute() || root.lexically_normal() != root) return false;
    if (SamePath(root, directory / FromUtf8(run))) return true;
    const auto name = root.filename().wstring();
    return name.size() == 16 && std::all_of(name.begin(), name.end(), [](wchar_t c) {
            return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'); })
        && Lower(root.parent_path().filename().wstring()) == L"audastra"
        && Lower(root.parent_path().parent_path().filename().wstring()) == L"maps";
}

#ifdef _WIN32
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE handle) noexcept : value(handle) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE && value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
std::uint64_t Join(DWORD high, DWORD low) noexcept { return (static_cast<std::uint64_t>(high) << 32) | low; }
struct Entry {
    bool directory = false;
    std::uint32_t volume = 0;
    std::uint64_t index = 0, size = 0, modified = 0;
    std::filesystem::path path;
};
std::optional<Entry> Identify(HANDLE handle, const std::filesystem::path& path) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    Entry entry;
    entry.directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!entry.directory && info.nNumberOfLinks != 1) return {};
    entry.volume = info.dwVolumeSerialNumber;
    entry.index = Join(info.nFileIndexHigh, info.nFileIndexLow);
    if (!entry.directory) {
        entry.size = Join(info.nFileSizeHigh, info.nFileSizeLow);
        entry.modified = Join(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
    }
    entry.path = path;
    return entry;
}
HANDLE OpenEntry(const std::filesystem::path& path, DWORD access, DWORD share) {
    return CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}
bool Missing(DWORD error) noexcept { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }

struct Stored {
    MapTestCopyKind kind = MapTestCopyKind::Test;
    std::int64_t created = 0;
    std::vector<std::filesystem::path> roots;
    std::vector<MapTestCopyProcess> processes;
    std::vector<Entry> entries; // 每个目录先于它的内容
};
template <class T> bool Number(std::string_view text, T& value) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}
std::vector<std::string_view> Fields(std::string_view line, std::size_t count) {
    std::vector<std::string_view> fields; // 最后一项是剩下的整段（路径里可以有空格）
    while (fields.size() + 1 < count) {
        const auto space = line.find(' ');
        if (space == std::string_view::npos) return {};
        fields.push_back(line.substr(0, space));
        line.remove_prefix(space + 1);
    }
    fields.push_back(line);
    return fields;
}
std::optional<Stored> Parse(std::string_view text) {
    Stored stored;
    bool header = false, ended = false;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        if (newline == std::string_view::npos || ended) return {};
        const auto line = text.substr(0, newline);
        text.remove_prefix(newline + 1);
        if (!header) { if (line != kHeader) return {}; header = true; continue; }
        if (line == "end") { ended = true; continue; }
        const auto space = line.find(' ');
        if (space == std::string_view::npos) return {};
        const auto key = line.substr(0, space), rest = line.substr(space + 1);
        if (key == "kind") {
            if (rest != "test" && rest != "prepared") return {};
            stored.kind = rest == "prepared" ? MapTestCopyKind::Prepared : MapTestCopyKind::Test;
        } else if (key == "created") {
            if (!Number(rest, stored.created)) return {};
        } else if (key == "process") {
            const auto fields = Fields(rest, 2); MapTestCopyProcess process;
            if (fields.size() != 2 || !Number(fields[0], process.id) || !Number(fields[1], process.created)) return {};
            stored.processes.push_back(process);
        } else if (key == "root") stored.roots.push_back(FromUtf8(rest));
        else if (key == "dir" || key == "file") {
            const auto fields = Fields(rest, 5); Entry entry; entry.directory = key == "dir";
            if (fields.size() != 5 || !Number(fields[0], entry.volume) || !Number(fields[1], entry.index)
                || !Number(fields[2], entry.size) || !Number(fields[3], entry.modified)) return {};
            entry.path = FromUtf8(fields[4]);
            stored.entries.push_back(std::move(entry));
        } else return {};
        if (stored.entries.size() > kMaximumEntries || stored.processes.size() > 256 || stored.roots.size() > 4) return {};
    }
    if (!header || !ended) return {}; // 没写完的登记不能当成完整清单
    return stored;
}
bool Under(const std::filesystem::path& path, const std::filesystem::path& root) {
    if (path.lexically_normal() != path) return false;
    const auto relative = path.lexically_relative(root);
    return !relative.empty() && relative.begin()->native() != L"..";
}
enum class Removal { Removed, Gone, InUse, Changed };
Removal Remove(const Entry& expected) {
    Handle handle(OpenEntry(expected.path, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ));
    if (handle.value == INVALID_HANDLE_VALUE) return Missing(GetLastError()) ? Removal::Gone : Removal::InUse;
    const auto actual = Identify(handle.value, expected.path);
    if (!actual || actual->directory != expected.directory || actual->volume != expected.volume || actual->index != expected.index
        || actual->size != expected.size || actual->modified != expected.modified) return Removal::Changed;
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (SetFileInformationByHandle(handle.value, FileDispositionInfo, &disposition, sizeof(disposition))) return Removal::Removed;
    // 目录里还有登记之外的东西：保留。
    return GetLastError() == ERROR_DIR_NOT_EMPTY ? Removal::Changed : Removal::InUse;
}
#endif
} // namespace

MapTestCopyProcess DescribeMapTestProcess(std::uint32_t processId) noexcept {
    MapTestCopyProcess result; result.id = processId;
#ifdef _WIN32
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId));
    if (!process.value || process.value == INVALID_HANDLE_VALUE) return result;
    DWORD exitCode = 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetExitCodeProcess(process.value, &exitCode) || exitCode != STILL_ACTIVE
        || !GetProcessTimes(process.value, &created, &exited, &kernel, &user)) return result;
    result.created = Join(created.dwHighDateTime, created.dwLowDateTime);
#endif
    return result;
}
MapTestCopyProcess CurrentMapTestProcess() noexcept {
#ifdef _WIN32
    return DescribeMapTestProcess(GetCurrentProcessId());
#else
    return {};
#endif
}

Status RegisterMapTestCopies(const std::filesystem::path& directory, std::string_view run,
    const MapTestCopyRegistration& registration) {
#ifdef _WIN32
    try {
        if (!directory.is_absolute() || !ValidRun(run) || registration.roots.empty() || registration.roots.size() > 4)
            return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本登记的位置或名称无效。");
        std::ostringstream text;
        text << kHeader << "\nkind " << (registration.kind == MapTestCopyKind::Prepared ? "prepared" : "test")
             << "\ncreated " << std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count() << '\n';
        for (const auto& process : registration.processes)
            if (process.id && process.created) text << "process " << process.id << ' ' << process.created << '\n';
        std::size_t count = 0;
        for (const auto& given : registration.roots) {
            const auto root = given.lexically_normal();
            if (!OwnedRoot(root, directory, run))
                return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本不在测试专用目录里，没有登记。");
            text << "root " << IO::PathUtf8(root) << '\n';
            std::vector<std::filesystem::path> pending{root};
            while (!pending.empty()) {
                const auto current = pending.back(); pending.pop_back();
                std::optional<Entry> entry;
                {
                    // 准备流程此刻可能还握着这些文件的只读租约：只要属性，不争占用。
                    const Handle handle(OpenEntry(current, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE));
                    if (handle.value != INVALID_HANDLE_VALUE) entry = Identify(handle.value, current);
                }
                if (!entry || ++count > kMaximumEntries)
                    return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本目录无法完整核对，没有登记。");
                text << (entry->directory ? "dir " : "file ") << entry->volume << ' ' << entry->index << ' ' << entry->size << ' '
                     << entry->modified << ' ' << IO::PathUtf8(entry->path) << '\n';
                if (entry->directory)
                    for (const auto& child : std::filesystem::directory_iterator(current)) pending.push_back(child.path());
            }
        }
        text << "end\n";
        const auto target = RegistrationPath(directory, run);
        auto temporary = target; temporary += L".tmp";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            const auto bytes = text.str();
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            output.flush();
            if (!output) return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本登记没有写成。");
        }
        if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            std::error_code ignored; std::filesystem::remove(temporary, ignored);
            return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本登记没有写成。");
        }
        return Status::Ok();
    } catch (const std::exception&) {
        return Fail("MAP_TEST_COPY_REGISTRATION", "测试副本登记没有写成。");
    }
#else
    (void)directory; (void)run; (void)registration;
    return Fail("MAP_TEST_PLATFORM", "测试副本登记仅支持 Windows。");
#endif
}

void ForgetMapTestCopies(const std::filesystem::path& directory, std::string_view run) noexcept {
    try {
        if (!ValidRun(run)) return;
        std::error_code ignored; std::filesystem::remove(RegistrationPath(directory, run), ignored);
    } catch (...) {}
}

MapTestCopySweep SweepMapTestCopies(const std::filesystem::path& directory, std::chrono::system_clock::time_point now) {
    MapTestCopySweep result;
#ifdef _WIN32
    try {
        std::error_code ec;
        std::vector<std::filesystem::path> registrations;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == kExtension && registrations.size() < kMaximumRegistrations) registrations.push_back(it->path());
        for (const auto& path : registrations) {
            const auto run = IO::PathUtf8(path.stem());
            if (!ValidRun(run)) continue;
            const auto bytes = IO::ReadFileBytes(path, kMaximumBytes);
            if (!bytes.Succeeded()) continue;
            const auto stored = Parse(std::string_view(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()));
            ++result.registrations;
            const bool owned = stored && !stored->roots.empty()
                && std::all_of(stored->roots.begin(), stored->roots.end(), [&](const auto& root) { return OwnedRoot(root, directory, run); })
                && std::all_of(stored->entries.begin(), stored->entries.end(), [&](const auto& entry) {
                    return std::any_of(stored->roots.begin(), stored->roots.end(), [&](const auto& root) { return Under(entry.path, root); }); });
            if (!owned) { ++result.changed; continue; }
            const bool running = std::any_of(stored->processes.begin(), stored->processes.end(), [](const auto& process) {
                return DescribeMapTestProcess(process.id) == process; });
            const auto age = now - std::chrono::system_clock::time_point(std::chrono::seconds(stored->created));
            if (running || (stored->kind == MapTestCopyKind::Prepared && age < kPreparedCopyGrace)) { ++result.inUse; continue; }
            bool inUse = false, changed = false;
            // 登记时每个目录先于它的内容；倒着删，先文件后目录。
            for (auto entry = stored->entries.rbegin(); entry != stored->entries.rend(); ++entry) {
                switch (Remove(*entry)) {
                case Removal::Removed: if (!entry->directory) { ++result.removedFiles; result.removedBytes += entry->size; } break;
                case Removal::Gone: break;
                case Removal::InUse: inUse = true; break;
                case Removal::Changed: changed = true; break;
                }
            }
            if (inUse) ++result.inUse;
            else if (changed) ++result.changed;
            else { ForgetMapTestCopies(directory, run); ++result.removedRuns; }
        }
    } catch (const std::exception&) {} // 清理是顺带的事：出错就留到下次
#else
    (void)directory; (void)now;
#endif
    return result;
}

} // namespace War3Map::Services
