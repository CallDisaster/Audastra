#pragma once

#include "War3MapCore/Codec.h"
#include "War3MapCore/EditorSession.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::ObjectData {

enum class NativeObjectTable : std::uint8_t {
    Original,
    Custom,
};

enum class NativeValueType : std::int32_t {
    Int32 = 0,
    Real = 1,
    Unreal = 2,
    String = 3,
};

// 各操作单独授权；能编辑不代表可以接受模板整类替换。
enum class NativeObjectOperation : std::uint8_t {
    PreserveSource,
    Edit,
    ReplaceFromTemplate,
};

// 第 1 版里装饰物每种变化的颜色各记成一个字段（dvr0…dvr9、dvg、dvb），末位是第几种变化，0 表示第 10 种。
// 第 2 版起合成 dvr1、dvg1、dvb1，变化的编号另记；原版编辑器和游戏读旧文件时也是这样换的。不是这种字段时返回空。
[[nodiscard]] std::optional<std::uint32_t> Version1ColourVariation(std::string_view fieldId) noexcept;

class NativeObjectDocument final : public CodecDocument {
public:
    // 显式创建经典 v2 空表；未知版本不会被猜测为可写格式。
    [[nodiscard]] static Result<NativeObjectDocument> CreateEmpty(
        ObjectType type, std::int32_t version = 2);
    [[nodiscard]] std::string FormatName() const override;
    [[nodiscard]] ObjectType Type() const noexcept;
    // 写出时用的版本。第 1 版没改过照原字节写回；一改就按第 2 版写出，和原版编辑器存图时一样。
    [[nodiscard]] std::int32_t Version() const noexcept;
    [[nodiscard]] std::span<const ObjectRecord> Objects() const noexcept;
    [[nodiscard]] const ObjectRecord* FindObject(const ObjectKey& key) const noexcept;
    // 第 3 版在对象编号与字段数量之间的整数段，按原值和顺序给出；每个对象恰好一个时可以编辑。
    [[nodiscard]] std::optional<std::span<const std::int32_t>> Version3UnknownValues(
        const ObjectKey& object) const noexcept;
    // 只读取得实际二进制存储类型；缺对象/字段、不安全或歧义文档返回空，绝不从 Value 猜 Real/Unreal。
    [[nodiscard]] std::optional<NativeValueType> ModificationValueType(
        const ObjectKey& object, const ModificationKey& modification) const noexcept;
    // 一个对象全部修改的存储类型，先后和 modifications 一样；取不全时返回空表。
    [[nodiscard]] std::vector<NativeValueType> ModificationValueTypes(const ObjectKey& object) const;
    // 只读计算现在写出来的实际 wire 大小，不序列化、不复制字段，也不从元数据猜存储类型。
    // 不安全、不能编辑或内部存储不一致时返回空；对象大小包含对象头。
    [[nodiscard]] std::optional<std::size_t> SerializedByteSize() const noexcept;
    [[nodiscard]] std::optional<std::size_t> ObjectSerializedByteSize(
        const ObjectKey& object) const noexcept;
    [[nodiscard]] bool IsStructurallySafe() const noexcept;
    [[nodiscard]] bool Supports(NativeObjectOperation operation) const noexcept;
    [[nodiscard]] bool IsEditable() const noexcept;
    // 不能编辑时给作者看的原因，写明涉及的对象；可以编辑时为空。
    [[nodiscard]] std::string EditBlockReason() const;
    [[nodiscard]] std::size_t OriginalObjectCount() const noexcept;
    [[nodiscard]] std::size_t CustomObjectCount() const noexcept;

    // 修改既有字段的值（类型必须保持不变）。
    [[nodiscard]] Status SetModification(
        const ObjectKey& object,
        const ModificationKey& modification,
        Value value);

    // 向已有对象追加新的 modification 字段。
    [[nodiscard]] Status AddModification(
        const ObjectKey& object,
        const ModificationKey& modification,
        NativeValueType valueType,
        Value value);

    // 移除一条精确身份的覆盖，恢复原版/父对象的继承值。
    [[nodiscard]] Status RemoveModification(
        const ObjectKey& object, const ModificationKey& modification);

    // 创建新的自定义对象（继承自 parentRawcode）。
    [[nodiscard]] Status AddCustomObject(
        const std::string& rawcode,
        const std::string& parentRawcode);

    // 在 Original 表添加原版对象的空覆盖，不创建自定义对象或改变游戏目录。
    [[nodiscard]] Status AddOriginalObject(const std::string& rawcode);

    // 复制 Custom 表中的对象及全部字段，保留父对象、原始值类型、等级/数据/变体。
    // 源字节中可安全透传的字段不经展示层重编码。
    [[nodiscard]] Status CloneCustomObject(
        const ObjectKey& source,
        const std::string& newRawcode);

    // 仅移除该 Original 表记录及其字段覆盖，恢复全部标准值；不删除游戏中的原版对象。
    [[nodiscard]] Status RemoveOriginalObjectOverrides(const ObjectKey& object);

    // 删除自定义对象及其全部 modification。仅允许删除 Custom 表中的对象。
    [[nodiscard]] Status DeleteCustomObject(const ObjectKey& object);

    // 一个值都没有改，也换成第 2 版写出。
    [[nodiscard]] Status UpgradeFormat();

private:
    friend class NativeObjectCodec;

    struct ModificationStorage {
        std::array<std::byte, 4> fieldId{};
        NativeValueType valueType = NativeValueType::Int32;
        std::int32_t levelOrVariation = 0;
        std::int32_t dataIndex = 0;
        std::array<std::byte, 4> endMarker{};
        std::size_t sourceOffset = 0;
        std::size_t sourceLength = 0;
        std::size_t valueOffset = 0;
        std::size_t valueLength = 0;
        std::size_t publicModificationIndex = 0;
        Value value = std::int32_t{0};
        bool changed = false;
        bool isNew = false;  // 新增的 modification，无源字节
    };

    struct ObjectStorage {
        NativeObjectTable table = NativeObjectTable::Original;
        std::array<std::byte, 4> originalId{};
        std::array<std::byte, 4> newId{};
        std::size_t publicObjectIndex = 0;
        std::vector<std::int32_t> version3UnknownValues;
        std::vector<ModificationStorage> modifications;
        bool deleted = false;  // 标记删除的自定义对象
    };

    [[nodiscard]] Status RequireEditable(std::string_view operation) const;
    void MarkEdited();
    [[nodiscard]] Status RemoveObjectRecord(const ObjectKey& object, NativeObjectTable table);
    [[nodiscard]] std::optional<std::size_t> StoredObjectSerializedByteSize(
        const ObjectStorage& object) const noexcept;

    ObjectType type_ = ObjectType::Unit;
    std::int32_t version_ = 0;
    bool structurallySafe_ = false;
    bool editable_ = false;
    bool edited_ = false;
    std::size_t originalObjectCount_ = 0;
    std::size_t customObjectCount_ = 0;
    std::string sourceSha256_;
    std::vector<std::byte> sourceBytes_;
    std::vector<ObjectRecord> objects_;
    std::vector<ObjectStorage> storage_;
    std::vector<Diagnostic> parseDiagnostics_;
    std::string identityConflict_;  // 第一处重复对象/字段的作者可读说明
    std::string version3MultipleSets_;  // 第 3 版里第一个字段组数不是 1 的对象；为空表示结构解释唯一
};

class NativeObjectCodec final : public IFormatCodec {
public:
    explicit NativeObjectCodec(ObjectType type) noexcept;

    [[nodiscard]] ObjectType Type() const noexcept;
    [[nodiscard]] std::string Name() const override;
    [[nodiscard]] CodecParseResult Parse(
        std::span<const std::byte> input) const override;
    [[nodiscard]] Status Validate(const CodecDocument& document) const override;
    [[nodiscard]] Result<std::vector<std::byte>> Serialize(
        const CodecDocument& document) const override;
    [[nodiscard]] SemanticDiff Diff(
        const CodecDocument& before,
        const CodecDocument& after) const override;
    [[nodiscard]] CodecInspection Inspect(
        const CodecDocument& document) const override;
    [[nodiscard]] Result<War3Map::ObjectPatch> BuildPatch(
        const NativeObjectDocument& document,
        std::filesystem::path relativePath,
        std::string summary) const;

private:
    ObjectType type_;
};

} // namespace War3Map::ObjectData
