#include "ObjectAppearance.h"

#include "EditorProject.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/ObjectData/SkinObjectCatalog.h"

#include <QTimer>

#include <array>
#include <string>
#include <utility>

namespace War3Map::QtProject {

// 外观只在换图、保存、撤销越过一次保存时变化，平时每次查询只比较几个标识。
class ObjectAppearanceCache final {
public:
    struct Entry {
        bool ready = false;
        std::string source;
        const void* native = nullptr;
        std::uint64_t saved = 0, edited = 0;
        std::shared_ptr<const ObjectData::SkinFieldOverlay> value;
    };
    std::array<Entry, 7> entries;
};

namespace {
// 查询可能发生在界面刷新中途，提示放到下一轮事件再加。
void ReportLater(const EditorProject& project, std::vector<Diagnostic> diagnostics) {
    for (auto& item : diagnostics) item.severity = DiagnosticSeverity::Warning;
    auto* owner = const_cast<EditorProject*>(&project);
    QTimer::singleShot(0, owner, [owner, diagnostics = std::move(diagnostics)] { owner->AddDiagnostics(diagnostics); });
}
} // namespace

std::shared_ptr<const ObjectData::SkinFieldOverlay> ProjectObjectAppearance(const EditorProject& project,
    ObjectData::ObjectType type) {
    const auto index = static_cast<std::size_t>(type);
    if (!project.archiveSession_ || index >= project.objectDocuments_.size()) return nullptr;
    if (!project.objectAppearance_) project.objectAppearance_ = std::make_shared<ObjectAppearanceCache>();
    const auto& session = *project.archiveSession_;
    const auto* native = project.nativeObjectDocuments_[index].get();
    const auto* edited = project.objectDocuments_[index].get();
    const auto& history = project.skinObjectHistory_[index];
    auto& entry = project.objectAppearance_->entries[index];
    const auto editedSave = edited ? edited->SavePoint() : history.SavePoint();
    if (entry.ready && entry.native == native && entry.saved == history.SavePoint() && entry.edited == editedSave
        && entry.source == session.SourceSha256()) return entry.value;
    entry = {true, session.SourceSha256(), native, history.SavePoint(), editedSave, nullptr};
    const auto name = ObjectData::SkinObjectFileName(type);
    if (session.OpenedDirectoryLacks(name)) return nullptr;
    const auto member = session.ReadExactMember(name);
    if (!member.Succeeded() || !member.value) {
        ReportLater(project, member.diagnostics);
        return nullptr;
    }
    const auto records = native ? native->Objects() : std::span<const ObjectData::ObjectRecord>{};
    auto appearance = history.Appearance(type, edited, records, *member.value);
    if (appearance.Succeeded() && appearance.value) entry.value = std::move(*appearance.value);
    else ReportLater(project, std::move(appearance.diagnostics));
    return entry.value;
}

} // namespace War3Map::QtProject
