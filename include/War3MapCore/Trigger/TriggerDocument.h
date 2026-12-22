#pragma once

#include "War3MapCore/Codec.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Trigger {

constexpr std::int32_t kWtgVersion = 7;
// 混乱之治格式：没有分类/触发器注释标志、变量数组大小和块状动作的子节点。
constexpr std::int32_t kWtgLegacyVersion = 4;
constexpr std::int32_t kWctVersion = 1;
// 早期格式：没有地图头注释与自定义代码段，只有各触发器的自定义文本。
constexpr std::int32_t kWctLegacyVersion = 0;
constexpr std::uint32_t kInvalidNodeIndex = 0xffffffffU;

struct RawText {
    std::string text;
    TextEncoding encoding = TextEncoding::Utf8;
    std::vector<std::byte> originalBytes;

    [[nodiscard]] Result<std::vector<std::byte>> ToBytes() const;
};

// 复用 WTG/WCT 的逐段解码：严格 UTF-8、GB18030，最后为保留字节的 Latin-1。
// text 是展示用 UTF-8；originalBytes 和 encoding 用于未修改往返及原编码写回。
[[nodiscard]] RawText DecodeSourceText(std::span<const std::byte> raw);
// 编码已经由别处认定时按它解码；字节不符合该编码时为空。
[[nodiscard]] std::optional<RawText> DecodeSourceText(std::span<const std::byte> raw, TextEncoding encoding);

struct CategoryRecord {
    StableId id = 0;
    std::int32_t categoryId = 0;
    RawText name;
    std::int32_t comment = 0;
    OriginSpan origin;
};

struct VariableRecord {
    StableId id = 0;
    RawText name;
    RawText typeName;
    std::int32_t unknown = 1;
    std::int32_t isArray = 0;
    std::int32_t size = 1;
    std::int32_t hasDefault = 0;
    RawText value;
    OriginSpan origin;
};

struct ArgumentNode {
    StableId id = 0;
    std::int32_t type = 0;
    RawText value;
    std::int32_t insertCall = 0;
    std::optional<std::uint32_t> callEca;
    std::int32_t insertIndex = 0;
    std::optional<std::uint32_t> indexArgument;
    OriginSpan origin;
};

struct EcaNode {
    StableId id = 0;
    StableId sourceTriggerId = 0;
    std::int32_t type = 0;
    std::optional<std::int32_t> childId;
    RawText name;
    std::int32_t enabled = 1;
    std::vector<std::uint32_t> arguments;
    std::vector<std::uint32_t> children;
    std::filesystem::path uiSource;
    std::string uiLayer;
    std::string uiSignature;
    OriginSpan origin;
};

struct TriggerRecord {
    StableId id = 0;
    RawText name;
    RawText description;
    std::int32_t type = 0;
    std::int32_t enabled = 1;
    std::int32_t customTextFlag = 0;
    std::int32_t initiallyClosed = 0;
    std::int32_t runOnInit = 0;
    std::int32_t categoryId = 0;
    std::vector<std::uint32_t> ecas;
    RawText customText;
    OriginSpan origin;
};

struct WctHeader {
    std::int32_t version = kWctVersion;
    RawText customComment;
    RawText customCode;
};

class TriggerDocument final : public CodecDocument {
public:
    [[nodiscard]] std::string FormatName() const override;

    // 只读暴露解析器建立的来源 seal（原始 WTG/WCT 与 UI Catalog 身份）。
    // 普通复制共享同一份 seal；编辑器只能修改文档 IR，不能替换来源记录。
    [[nodiscard]] bool HasTrustedSourceSeal() const noexcept;
    [[nodiscard]] std::string_view SourceWtgSha256() const noexcept;
    [[nodiscard]] std::string_view SourceWctSha256() const noexcept;
    [[nodiscard]] std::string_view UiCatalogSha256() const noexcept;
    // 只有受限代码身份服务经Core重核后可建立；普通IR/客户端不能构造。
    [[nodiscard]] Status VerifyCodeIdentityAuthorization(const TriggerDocument& original) const;
    // 只换触发器的稳定编号，顺序与 triggers 一致；来源记录里按编号记的原字节信息跟着换。
    void AssignTriggerIds(std::span<const StableId> ids);

    std::vector<CategoryRecord> categories;
    std::int32_t wtgVersion = kWtgVersion; // 读入的格式版本，原样写回（kWtgVersion 或 kWtgLegacyVersion）
    std::int32_t variablesHeader = 2;
    std::vector<VariableRecord> variables;
    std::vector<TriggerRecord> triggers;
    std::vector<EcaNode> ecaNodes;
    std::vector<ArgumentNode> argumentNodes;
    WctHeader wct;
    std::uint16_t idSeat = 0;  // 新建记录的编号分段：单机为 0，联机时每人一段，各自新建的编号互不相撞
    std::uint64_t idFloor = 0; // 联机时本段里已经用过的计数：删掉的编号别人那里可能还在，不再分给新建的内容

private:
    struct SourceSeal;
    std::shared_ptr<const SourceSeal> sourceSeal_;
    std::shared_ptr<const TriggerDocument> codeIdentityAuthorization_;

    friend class WtgWctCodec;
    friend class TriggerCodeEditor; // 只为转回 T 的探测文档复用同一 seal，不能新建或替换来源记录。
    friend class PreparedTriggerCodeIdentityChange;
};

struct EncodedTriggerDocument {
    std::vector<std::byte> wtg;
    std::vector<std::byte> wct;
};

struct TriggerInspection {
    std::size_t categoryCount = 0;
    std::size_t variableCount = 0;
    std::size_t triggerCount = 0;
    std::size_t ecaCount = 0;
    std::size_t argumentCount = 0;
    std::size_t customTextSlotCount = 0;
    std::size_t eventCount = 0;
    std::size_t conditionCount = 0;
    std::size_t actionCount = 0;
    std::size_t callCount = 0;
};

} // namespace War3Map::Trigger
