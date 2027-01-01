#include "EditorProject.h"

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectReferenceIndex.h"

namespace War3Map::QtProject {

// 物体管理每点一行、一次删多个物体都要查：索引按工程内容只建一次。
struct EditorProject::DeletionIndexes {
    std::uint64_t generation = 0;
    ObjectData::ObjectReferenceIndex objects;
    std::map<ObjectData::ObjectType, std::vector<Services::ComputedIdPlace>> computedIds;
};

EditorProject::DeletionScripts EditorProject::CaptureDeletionScripts() const {
    DeletionScripts scripts;
    VisitAssetBytes([](const QString& key) { return key.endsWith(QLatin1String(".lua")) || key.endsWith(QLatin1String(".j")); },
        [&](const QString& path, std::vector<std::byte> bytes) {
            if (!bytes.empty()) scripts.files.emplace_back(path.toStdString(), std::move(bytes));
        }, scripts.unread);
    return scripts;
}

Services::ObjectDeletionAssessment EditorProject::AssessDeletion(const ObjectData::ObjectKey& subject,
    const DeletionScripts* scripts, std::span<const ObjectData::ObjectKey> together) const {
    std::vector<ObjectData::ObjectRecordSource> objects;
    for (std::size_t i = 0; i < objectDocuments_.size(); ++i) {
        const auto type = static_cast<ObjectData::ObjectType>(i);
        const auto* document = objectDocuments_[i].get();
        // 没有载入的类型：原图确实没有这个成员才是“缺失”（零个对象）；有成员却没载入是读不了，引用看不全。
        const bool present = archiveSession_ && archiveSession_->HasMember(ObjectData::NativeFileName(type));
        objects.push_back({type, "table/" + std::string(ObjectData::LniFileName(type)),
            document ? ObjectData::ReferenceInputState::Ready
                     : present ? ObjectData::ReferenceInputState::Unreadable : ObjectData::ReferenceInputState::Missing,
            document ? document->Objects() : std::span<const ObjectData::ObjectRecord>{}});
    }
    const auto edited = mapEdits_ ? mapEdits_->SharedSnapshot() : nullptr;
    Services::ProjectReferenceInputs inputs;
    inputs.triggers = triggerDocument_.get();
    inputs.catalog = uiCatalog_.get();
    inputs.objects = objects;
    inputs.map = edited ? edited.get() : mapDocument_.get();
    inputs.schema = objectFieldSchema_.get();

    const auto generation = ReferenceGeneration();
    if (!deletionIndexes_ || deletionIndexes_->generation != generation) {
        const auto empty = MapDocument::FromMembers({});
        deletionIndexes_ = std::make_shared<DeletionIndexes>(DeletionIndexes{generation,
            ObjectData::ObjectReferenceIndex::Build(objects, inputs.map ? *inputs.map : empty, inputs.schema), {}});
    }
    Services::ObjectDeletionPrebuilt prebuilt;
    prebuilt.objects = &deletionIndexes_->objects;
    prebuilt.project = &References();
    if (inputs.triggers && inputs.catalog) {
        auto [found, added] = deletionIndexes_->computedIds.try_emplace(subject.type);
        if (added) found->second = Services::FindComputedObjectIds(*inputs.triggers, *inputs.catalog, subject.type);
        prebuilt.computedIds = &found->second;
    }
    std::vector<Services::ScriptSourceInput> supplied;
    if (scripts) for (const auto& [name, bytes] : scripts->files) supplied.push_back({name, bytes});
    return Services::AssessObjectDeletion(inputs, subject, supplied, prebuilt, together);
}

} // namespace War3Map::QtProject
