#include "War3MapCore/Services/RecycleBin.h"

#include <Windows.h>
#include <shellapi.h>
#include <shobjidl_core.h>
#include <wrl/client.h>

#include <atomic>
#include <optional>
#include <string>
#include <thread>

namespace War3Map::Services {
namespace {

class RecycleSink final : public IFileOperationProgressSink {
public:
    bool permanent = false;                          // 系统准备直接删掉，被这里拦下
    HRESULT result = E_FAIL;
    std::optional<std::filesystem::path> recycledTo;

    IFACEMETHODIMP QueryInterface(REFIID iid, void** object) override {
        if (object == nullptr) return E_POINTER;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IFileOperationProgressSink)) { *object = nullptr; return E_NOINTERFACE; }
        *object = static_cast<IFileOperationProgressSink*>(this);
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        const auto left = --references_;
        if (left == 0) delete this;
        return left;
    }

    IFACEMETHODIMP PreDeleteItem(DWORD flags, IShellItem*) override {
        if ((flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) != 0) return S_OK;
        permanent = true;
        return E_ABORT;
    }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT deleted, IShellItem* created) override {
        result = deleted;
        PWSTR name = nullptr;
        if (created != nullptr && SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name != nullptr) recycledTo = name;
        CoTaskMemFree(name);
        return S_OK;
    }

    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }

private:
    ~RecycleSink() = default;
    std::atomic<ULONG> references_{1};
};

struct Outcome {
    HRESULT result = E_FAIL;
    bool permanent = false;
    std::optional<std::filesystem::path> recycledTo;
};

// 调用线程已经是 STA。
Outcome Recycle(const std::filesystem::path& file) {
    using Microsoft::WRL::ComPtr;
    Outcome outcome;
    ComPtr<IFileOperation> operation;
    ComPtr<IShellItem> item;
    ComPtr<RecycleSink> sink;
    sink.Attach(new RecycleSink);
    outcome.result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
    if (SUCCEEDED(outcome.result))
        outcome.result = operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NO_UI | FOF_NORECURSION | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE);
    if (SUCCEEDED(outcome.result)) outcome.result = SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(outcome.result)) outcome.result = operation->DeleteItem(item.Get(), sink.Get());
    if (SUCCEEDED(outcome.result)) {
        outcome.result = operation->PerformOperations();
        if (SUCCEEDED(outcome.result)) outcome.result = sink->result;
    }
    outcome.permanent = sink->permanent;
    outcome.recycledTo = sink->recycledTo;
    return outcome;
}

} // namespace

Result<std::filesystem::path> MoveFileToRecycleBin(const std::filesystem::path& file) {
    using ResultPath = Result<std::filesystem::path>;
    const auto text = [](const std::filesystem::path& path) {
        const auto value = path.generic_u8string();
        return std::string(reinterpret_cast<const char*>(value.data()), value.size());
    };
    try {
        const auto absolute = std::filesystem::absolute(file).lexically_normal();
        Outcome outcome;
        // 外壳接口要求 STA，执行时还会处理窗口消息；放在单独的线程里，不打乱调用者。
        std::thread worker([&] {
            const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (FAILED(initialized)) { outcome.result = initialized; return; }
            try { outcome = Recycle(absolute); } catch (...) { outcome.result = E_FAIL; }
            CoUninitialize();
        });
        worker.join();
        if (outcome.permanent)
            return ResultPath::Failure("Files", std::string(kRecycleBinUnavailable), text(absolute) + "：所在磁盘没有回收站，文件没有删除。");
        std::error_code ec;
        if (FAILED(outcome.result) || !outcome.recycledTo || std::filesystem::exists(absolute, ec))
            return ResultPath::Failure("Files", "RECYCLE_BIN_FAILED", text(absolute) + "：不能放进回收站，文件可能正被占用。");
        return ResultPath::Success(std::move(*outcome.recycledTo));
    } catch (const std::exception&) {
        return ResultPath::Failure("Files", "RECYCLE_BIN_FAILED", "不能放进回收站。");
    }
}

} // namespace War3Map::Services
