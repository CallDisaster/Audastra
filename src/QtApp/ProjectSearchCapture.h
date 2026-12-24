#pragma once

#include "EditorProject.h"
#include "War3MapCore/Services/ProjectSearch.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Services { struct CodeCheckResult; }

namespace War3Map::QtApp {

struct ProjectSearchCaptureOptions {
    // 只挡坏数据：超过时那一类整个搜不到，所以要比真实的大地图宽得多。
    std::size_t maxAssetInputRows = 262144; // 源成员+全部edit+pending；不接受前缀准入。
    std::size_t maxAssetPathBytes = 64 * 1024 * 1024; // 总UTF8路径；单路径2048B。
    std::size_t maxCatalogSourceRows = 4096; // 完整manifest/document数。
    std::size_t maxCatalogDefinitions = 262144; // manifest保守定义账。
    std::size_t maxCatalogBytes = 64 * 1024 * 1024; // 原始文档+manifest元数据。
    std::size_t maxMapBytes = 512 * 1024 * 1024; // 当前七成员Snapshot原始输入字节账，不是RSS帽。
    [[nodiscard]] bool operator==(const ProjectSearchCaptureOptions&) const = default;
};

struct ProjectSearchCaptureStats {
    std::uint64_t prepareCalls = 0, typePreparations = 0, typeCacheHits = 0;
    std::uint64_t assetPreparations = 0, assetCacheHits = 0, assetMergeCalls = 0;
    std::uint64_t mapPreparations = 0, mapCacheHits = 0, mapSnapshotCalls = 0;
    std::uint64_t objectPreparations = 0, objectCacheHits = 0;
    std::size_t assetInputRows = 0, assetPathBytes = 0, ambiguousAssets = 0;
    std::size_t catalogSourceRows = 0, catalogDefinitions = 0, catalogBytes = 0;
    // 先数当前七个成员的字节再取共用快照；单位/装饰物附带W3I重复输入也收费。此数不是实际进程峰值内存。
    std::size_t mapSnapshotBytesCharged = 0, mapUniqueBytes = 0;
    bool typesReady = false;
    Services::ProjectSearchState assetState = Services::ProjectSearchState::Unavailable;
    Services::ProjectSearchState mapState = Services::ProjectSearchState::Unavailable;
    std::string typeReason, assetReason, mapReason, catalogManifestSha256;
};

// 标准物体和代码声明各由自己的只读目录提供；没有时那一类如实写成没有载入。
void AddSearchCatalogs(Services::ProjectSearchContext& context, const ObjectData::StandardObjectCatalog* standard,
    const Services::CodeCheckResult* code);

// 抄下来的一份内容，交给后台线程整理索引；抄完以后工程照常修改。
// 函数目录、原版目录和代码索引不抄，留着引用：读完以前工程不在原处改函数目录（见 uiCatalogBackgroundReaders_）。
struct ProjectSearchCopy {
    Services::ProjectSearchContext context; // 触发器、物体和文件指向下面这几份
    std::shared_ptr<Trigger::TriggerDocument> triggers;
    // 动作和参数两张表最大，分几段同时抄；在后台接成一张，放进 triggers。
    std::vector<std::vector<Trigger::EcaNode>> actions;
    std::vector<std::vector<Trigger::ArgumentNode>> arguments;
    std::shared_ptr<const Trigger::UiCatalog> catalog; // 为空时不解析参数类型
    std::array<std::vector<ObjectData::ObjectRecord>, 7> records;
    std::array<Services::ProjectSearchObjectSource, 7> objects{};
    std::vector<std::string> fileIds, filePaths;
    std::vector<Services::ProjectSearchImportedFile> files;
    std::shared_ptr<const MapDocument> map;
    Services::MapDataQueryBinding mapBinding;
    bool mapOpaque = false;
    std::shared_ptr<const ObjectData::StandardObjectCatalog> standard;
    std::shared_ptr<const Services::CodeCheckResult> code;
    // 可以在任何线程上调用一次；参数类型表和地图摘要在这里才准备，不占界面线程。
    [[nodiscard]] Result<std::shared_ptr<const Services::ProjectSearchIndex>> Build(std::stop_token stop = {});
};

// 文档所属线程内同步Prepare→Borrow→Search；借用结果/Assets不得跨修改、异步或下次Prepare保存。
// 仅Prepare首次/真实域身份变化时做有界准备。Borrow不打开、读盘、rescan、散列或自动准备。
// 固定预算是准备上限，与每页用户的SearchOptions独立；超预算域如实Unavailable，其他域保留。
class ProjectSearchCapture final {
public:
    ProjectSearchCapture();
    ~ProjectSearchCapture();
    ProjectSearchCapture(const ProjectSearchCapture&) = delete;
    ProjectSearchCapture& operator=(const ProjectSearchCapture&) = delete;
    [[nodiscard]] Status Prepare(const QtProject::EditorProject& project, std::string projectIdentity,
        std::uint64_t openedGeneration, std::string contextRevision,
        const ProjectSearchCaptureOptions& options = {});
    [[nodiscard]] Result<Services::ProjectSearchContext> Borrow(const QtProject::EditorProject& project,
        std::string_view expectedRevision) const;
    // 触发器也在里面；standard 和 code 由调用者填。大地图上几份内容同时抄。
    [[nodiscard]] Result<std::shared_ptr<ProjectSearchCopy>> Copy(const QtProject::EditorProject& project,
        std::string_view expectedRevision) const;
    // 准备好的内容有多少行要整理，不含原版目录。
    [[nodiscard]] std::size_t Rows(const QtProject::EditorProject& project) const;
    [[nodiscard]] std::span<const QtProject::AssetEntry> Assets() const;
    [[nodiscard]] const ProjectSearchCaptureStats& Stats() const;
    void Reset();
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace War3Map::QtApp
