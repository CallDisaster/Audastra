#pragma once
#include "RuntimeFiles.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace Audastra::Runtime32 {
// 多开的窗口各用各的临时文件夹。地图自带的 DLL 常把自己的文件解到临时文件夹里一个固定的名字，几个窗口同时写同一个会互相弄坏。
// 建在作者的临时文件夹里，窗口关了就删。编辑器结束测试时启动器也一起没了，来不及删的由下一次开始时清掉：
// 旁边的 .lock 一直由启动器开着，别人删得掉它，就说明那个窗口早就不在了。
class WindowTemporary {
public:
    WindowTemporary() = default;
    WindowTemporary(const WindowTemporary&) = delete;
    WindowTemporary& operator=(const WindowTemporary&) = delete;
    ~WindowTemporary() { if (!folder_.empty()) Remove(folder_); } // 先删文件夹，再放开 .lock

    // 建不出来时返回 false，游戏照常用作者的临时文件夹。
    bool Create() {
        std::array<wchar_t, 32768> temporary{};
        const auto length = GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data());
        if (!length || length >= temporary.size()) return false;
        const auto root = std::filesystem::path(temporary.data()) / L"Audastra" / L"match";
        std::error_code error;
        std::filesystem::create_directories(root, error);
        if (error) return false;
        RemoveAbandoned(root);
        const auto folder = root / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        lock_ = std::make_unique<Handle>(CreateFileW(LockOf(folder).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (lock_->value == INVALID_HANDLE_VALUE || !CreateDirectoryW(folder.c_str(), nullptr)) return false;
        folder_ = folder;
        return true;
    }
    [[nodiscard]] const std::filesystem::path& Folder() const { return folder_; }

private:
    static std::wstring LockOf(const std::filesystem::path& folder) { return folder.wstring() + L".lock"; }
    static void Remove(const std::filesystem::path& folder) { std::error_code ignored; std::filesystem::remove_all(folder, ignored); }
    static void RemoveAbandoned(const std::filesystem::path& root) {
        std::vector<std::filesystem::path> folders;
        std::error_code error;
        for (std::filesystem::directory_iterator item(root, error), end; !error && item != end; item.increment(error)) {
            if (item->path().extension() == L".lock") (void)DeleteFileW(item->path().c_str());
            else folders.push_back(item->path());
        }
        for (const auto& folder : folders)
            if (DeleteFileW(LockOf(folder).c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) Remove(folder);
    }
    std::filesystem::path folder_;
    std::unique_ptr<Handle> lock_;
};
} // namespace Audastra::Runtime32
