#pragma once

#include "ProjectSearchCapture.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <chrono>
#include <functional>

class QThread;

namespace War3Map::QtApp {

// 全局搜索、命令面板和 AI 搜索共用的一份索引。内容多时在后台线程上整理，界面线程只抄一份内容；内容少时当场整理好。
// 内容变了以后旧的一份先留着回答，新的整理好再换。打开旧结果以前由 CurrentProjectSearchRow 在现在的内容里核对。
class ProjectSearchIndexer final : public QObject {
public:
    using Index = std::shared_ptr<const Services::ProjectSearchIndex>;
    using Ready = std::function<void(const Result<Index>&)>;
    struct Host {
        std::function<std::string()> window;   // 窗口身份
        std::function<std::string()> revision; // 现在内容的复合修订
        std::function<bool()> watched;         // 有人正看着搜索结果
        std::function<void()> refreshed;       // 后台换上了新的一份，或者看着的内容变过
    };
    ProjectSearchIndexer(QtProject::EditorProject& project, Host host, QObject* parent = nullptr);
    ~ProjectSearchIndexer() override;

    // 手上最新的一份，可能比现在的内容旧；还没有时返回原因（PROJECT_SEARCH_PREPARING 是正在整理）。
    [[nodiscard]] Result<Index> Latest();
    [[nodiscard]] bool Current() const;
    // 查询以前调用：手上的不是现在的内容就整理一份。内容少时返回以前已经整理好，内容多时稍后由 refreshed 通知。
    void Refresh();
    // 要一份不早于这一刻的，好了叫一次 ready，可能当场就叫。别人一直在改时，得到的是提出这一刻或之后的内容。
    void Request(Ready ready);
    // 内容变了。有人看着结果时，停下来 0.4 秒就重新整理；一直在变时最多隔 2 秒。
    void ContentChanged();
    // 打开了另一份内容：手上的和正在整理的都不要了。
    void Drop();
    // 现在的全部资源条目；打开资源那几行时核对用。
    [[nodiscard]] std::span<const QtProject::AssetEntry> Assets();

private:
    // 索引由哪一份内容整理出来。几份只读目录留着引用：换了一份时地址不会恰好相同。
    struct Content {
        std::string revision;
        std::uint64_t generation = 0;
        bool sourceUnsafe = false;
        std::shared_ptr<const Trigger::UiCatalog> catalog;
        std::shared_ptr<const ObjectData::StandardObjectCatalog> standard;
        std::shared_ptr<const Services::CodeCheckResult> code;
        [[nodiscard]] bool operator==(const Content&) const = default;
    };
    [[nodiscard]] Content Now() const;
    [[nodiscard]] Status Prepare();
    [[nodiscard]] bool Small(const Content& content) const;
    void Start();
    [[nodiscard]] Result<Index> BuildHere();
    void BuildBehind(std::shared_ptr<ProjectSearchCopy> copy);
    void Finish(Result<Index> result);
    void Schedule(std::chrono::milliseconds wait);
    void Due();

    QtProject::EditorProject& project_;
    Host host_;
    ProjectSearchCapture capture_;
    Index latest_;
    Content have_, building_;
    std::vector<Diagnostic> failure_;
    std::vector<Ready> waiting_, running_; // 等下一次整理的，等正在整理的这一次的
    QThread* worker_ = nullptr;
    std::stop_source stop_;
    QTimer due_, idle_;
    QElapsedTimer firstChange_;
};

} // namespace War3Map::QtApp
