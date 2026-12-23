#pragma once

#include "War3MapCore/Codec.h"
#include "War3MapCore/EditorSession.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/ObjectData/ReferenceAudit.h"

#include <cstddef>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::ObjectData {

class NativeObjectDocument;
class ObjectFieldSchema;
class StandardObjectCatalog;

class LniObjectDocument final : public CodecDocument {
public:
    struct CloneSource {
        std::string newRawcode;
        std::string sourceRawcode;
    };
    static constexpr std::size_t kMaximumCloneSources = 65'536;
    // 克隆物化阶段的 native wire 文档峰值；不是进程内所有副本的总堆预算。
    static constexpr std::size_t kMaximumNativeCloneProjectionBytes = 64ull * 1024ull * 1024ull;
    [[nodiscard]] std::string FormatName() const override;
    [[nodiscard]] ObjectType Type() const noexcept;
    [[nodiscard]] std::span<const ObjectRecord> Objects() const noexcept;
    [[nodiscard]] const ObjectRecord* FindObject(const ObjectKey& key) const noexcept;
    [[nodiscard]] bool IsStructurallySafe() const noexcept;
    [[nodiscard]] std::string DocumentFingerprint() const;

    // 编辑时检查的规则。别处来的内容（例如联机收到的）先用它们核对，写得进才收下。
    [[nodiscard]] static Status CheckObject(const std::string& rawcode, const std::optional<std::string>& parentRawcode);
    [[nodiscard]] static Status CheckModification(ObjectType type, const ModificationKey& modification, const Value& value);

    [[nodiscard]] Status SetModification(
        const ObjectKey& object,
        const ModificationKey& modification,
        Value value);
    // 只移除指定覆盖行，保留其余字段和未知原文。
    [[nodiscard]] Status RemoveModification(const ObjectKey& object, const ModificationKey& modification);
    [[nodiscard]] Status AddObject(
        const std::string& rawcode,
        const std::string& parentRawcode);
    // 原版物体的地图覆盖记录，没有 _parent；不会改写游戏资源。
    [[nodiscard]] Status AddOriginalObject(const std::string& rawcode);
    // 复制一个已有自定义对象的完整节，包括未知但可安全框定的原文。
    // 保留 _parent；新 rawcode 必须未占用。原版覆盖不能作为复制来源。
    [[nodiscard]] Status CloneCustomObject(
        const ObjectKey& source,
        const std::string& newRawcode);
    // 来源只由克隆操作记录；普通 LNI Parse 不从相似值猜测 native wire 类型。
    [[nodiscard]] std::span<const CloneSource> CloneSources() const noexcept;
    [[nodiscard]] Status PrepareNativeClones(NativeObjectDocument& nativeDocument) const;
    // 工程恢复以实际 native 基线验证来源、父级与拓扑；同事务新增的普通根
    // 先走严格的新增字段编码，不能从 LNI 相似值推测已有 native 来源类型。
    [[nodiscard]] Status RestoreCloneSources(std::span<const CloneSource> sources,
        const NativeObjectDocument& nativeBaseline,
        const ObjectFieldSchema* schema = nullptr,
        const StandardObjectCatalog* standardCatalog = nullptr);
    // 仅在成功切换到已包含新对象的地图基线后丢弃临时来源。
    void ClearCloneSources() noexcept;
    // 从撤销快照恢复时，只保留当前实际原生基线尚未拥有的克隆来源和新建标记（MarkCreated）。
    void DropSavedCloneSources(const NativeObjectDocument& baseline);
    // DropSavedCloneSources 去掉的来源：文档退回到保存以前时，外观文件仍要按它们还原（SkinObjectHistory）。
    [[nodiscard]] std::span<const CloneSource> SavedCloneSources() const noexcept { return savedCloneSources_; }
    // 这份内容是在第几次保存之后改出来的；撤销快照带着自己的值，和当前地图不一样时说明退回了更早的保存。
    [[nodiscard]] std::uint64_t SavePoint() const noexcept { return savePoint_; }
    void MarkSaved(std::uint64_t savePoint) noexcept { savePoint_ = savePoint; savedCloneSources_.clear(); savedCreated_.clear(); fieldEdits_.clear(); }
    // 新版地图把名称、图标另存在外观文件里。作者改过或恢复过的外观字段记在这里：改成的值可能恰好等于普通物编里
    // 原来的值，或者普通物编里本来就没有这个字段，只比较前后内容看不出来。保存后清空，撤销快照带着自己的记录。
    using FieldEdits = std::map<std::string, std::vector<ModificationKey>, std::less<>>;
    [[nodiscard]] const FieldEdits& EditedAppearanceFields() const noexcept { return fieldEdits_; }
    [[nodiscard]] bool AppearanceFieldEdited(std::string_view rawcode, const ModificationKey& field) const noexcept;
    void MarkAppearanceFieldEdited(const std::string& rawcode, const ModificationKey& field);
    // 作者新建的物体。地图里可能还有同编号的旧物体（同一次编辑里刚删掉的）：保存时先去掉旧记录再写入，也不沿用它的外观。
    // 用一个特殊的字段名放在上面那份记录里，撤销和工程保存都带着它。
    static constexpr std::string_view kCreatedMark = "*new";
    void MarkCreated(const std::string& rawcode) { MarkAppearanceFieldEdited(rawcode, {std::string(kCreatedMark), {}, {}, {}}); }
    [[nodiscard]] static bool Created(const FieldEdits& edits, std::string_view rawcode) noexcept;
    // 连同 DropSavedCloneSources 去掉的新建标记，用法同 SavedCloneSources。
    [[nodiscard]] FieldEdits EditsSinceSavePoint() const;
    // 上面那份记录的文字形式，没有记录时为空；和 DocumentFingerprint 合起来才说明有没有改动。
    [[nodiscard]] std::string AppearanceEditTag() const;
    [[nodiscard]] std::string EditFingerprint() const { return DocumentFingerprint() + AppearanceEditTag(); }
    [[nodiscard]] Status DeleteObject(
        const ObjectKey& object,
        const DeletionAuditToken& token);
    // 联机时别人已经在他那边核对过引用的删除。本机发起的删除一律走 DeleteObject。
    [[nodiscard]] Status RemoveSharedObject(const ObjectKey& object);
    // 一次改很多对象：每个对象单独取出来改，改完一起放回，行号只重排一遍。edit 拿到的文档里只有这一个对象，
    // 还没有时是空的；可以改它、删掉它或新建它，index 是它在 keys 里的位置。edit 返回假时这个对象保持原样，
    // 其余照常生效。返回没有生效的对象。
    using SingleObjectEdit = std::function<bool(LniObjectDocument& single, const ObjectKey& key, std::size_t index)>;
    [[nodiscard]] std::vector<ObjectKey> EditObjects(std::span<const ObjectKey> keys, const SingleObjectEdit& edit);

private:
    friend class LniObjectCodec;

    enum class LineKind : std::uint8_t {
        Blank,
        Comment,
        Section,
        Assignment,
        OpaqueContinuation,
    };

    struct SourceLine {
        LineKind kind = LineKind::Blank;
        std::string text;
        std::string ending;
        std::string prefix;
        std::string renderedValue;
        std::string suffix;
        std::uint64_t offset = 0;
    };

    [[nodiscard]] std::string Render() const;
    [[nodiscard]] std::string FingerprintRendered(std::string_view rendered) const;
    [[nodiscard]] Status RequireEditable(std::string_view operation) const;
    [[nodiscard]] Status AppendObject(const std::string& rawcode,
        const std::optional<std::string>& parentRawcode);
    // 删除对象时除了那几行以外要一起去掉的：复制来源、新建标记和改过的外观字段。
    void ForgetObject(const std::string& rawcode);

    ObjectType type_ = ObjectType::Unit;
    bool hasUtf8Bom_ = false;
    bool structurallySafe_ = true;
    std::string sourceSha256_;
    std::string preferredLineEnding_ = "\n";
    std::vector<SourceLine> lines_;
    std::vector<ObjectRecord> objects_;
    std::vector<CloneSource> cloneSources_;
    std::vector<CloneSource> savedCloneSources_;
    std::vector<std::string> savedCreated_;
    FieldEdits fieldEdits_;
    std::uint64_t savePoint_ = 0;
    std::vector<Diagnostic> parseDiagnostics_;
};

class LniObjectCodec final : public IFormatCodec {
public:
    explicit LniObjectCodec(ObjectType type) noexcept;

    [[nodiscard]] ObjectType Type() const noexcept;
    [[nodiscard]] std::string Name() const override;
    [[nodiscard]] CodecParseResult Parse(
        std::span<const std::byte> input) const override;
    [[nodiscard]] Status Validate(const CodecDocument& document) const override;
    [[nodiscard]] Result<std::vector<std::byte>> Serialize(
        const CodecDocument& document) const override;
    [[nodiscard]] Result<std::vector<std::byte>> SerializeWithFingerprint(
        const LniObjectDocument& document, std::string& fingerprint) const;
    [[nodiscard]] SemanticDiff Diff(
        const CodecDocument& before,
        const CodecDocument& after) const override;
    [[nodiscard]] CodecInspection Inspect(
        const CodecDocument& document) const override;
    [[nodiscard]] Result<War3Map::ObjectPatch> BuildPatch(
        const LniObjectDocument& document,
        std::filesystem::path relativePath,
        std::string summary) const;

private:
    [[nodiscard]] Result<std::vector<std::byte>> SerializeImpl(
        const CodecDocument& document, std::string* fingerprint) const;
    ObjectType type_;
};

// 将一组 ObjectRecord 直接渲染为 LNI 文本字节（用于从 native w3u 等导入）。
// 原始对象（无 parentRawcode）不写 _parent；自定义对象写 _parent。
// 无法安全编码为 LNI 的值（如 UnknownBytes）会被跳过并计入诊断。
[[nodiscard]] Result<std::vector<std::byte>> RenderObjectRecordsToLni(
    ObjectType type, std::span<const ObjectRecord> records);

} // namespace War3Map::ObjectData
