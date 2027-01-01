#include "War3MapCore/Services/ObjectDeletionAssessment.h"

#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <iterator>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace War3Map::Services {
namespace {

constexpr std::array<ObjectData::ObjectType, 7> kObjectTypes{
    ObjectData::ObjectType::Unit,
    ObjectData::ObjectType::Ability,
    ObjectData::ObjectType::Item,
    ObjectData::ObjectType::Buff,
    ObjectData::ObjectType::Upgrade,
    ObjectData::ObjectType::Doodad,
    ObjectData::ObjectType::Destructable,
};
constexpr std::size_t kMaxDisplayedEvidence = 32;

void AddReason(ObjectDeletionAssessment& result, std::string code,
    std::string source, std::string message) {
    result.reasons.push_back({std::move(code), std::move(source), std::move(message)});
}

bool WordCharacter(char character) {
    const auto value = static_cast<unsigned char>(character);
    return std::isalnum(value) || value == '_' || value >= 0x80;
}

// 编号写成四个字母，或写成同一个数（0x68666F6F、$68666F6F、1751543663）。
void ScanScriptText(ObjectDeletionAssessment& result,
    std::string_view text, const std::string& source) {
    const std::string& rawcode = result.subject.rawcode;
    if (rawcode.size() != 4) return;
    std::uint32_t number = 0;
    for (const char character : rawcode) number = number << 8 | static_cast<unsigned char>(character);
    std::size_t line = 1;
    const auto hit = [&](std::size_t offset) {
        ++result.scriptHintCount;
        if (result.scriptHints.size() < kMaxDisplayedEvidence) result.scriptHints.push_back({source, offset, line});
    };
    for (std::size_t offset = 0; offset < text.size(); ++offset) {
        if (offset + rawcode.size() <= text.size()
            && text.compare(offset, rawcode.size(), rawcode) == 0) hit(offset);
        else if (std::isdigit(static_cast<unsigned char>(text[offset])) || text[offset] == '$') {
            if (offset != 0 && WordCharacter(text[offset - 1])) continue;
            const bool prefixed = text.substr(offset).starts_with("0x") || text.substr(offset).starts_with("0X");
            const bool hexadecimal = prefixed || text[offset] == '$';
            const auto first = offset + (prefixed ? 2 : hexadecimal ? 1 : 0);
            std::size_t end = first;
            while (end < text.size() && WordCharacter(text[end])) ++end;
            std::uint32_t value = 0;
            const auto parsed = std::from_chars(text.data() + first, text.data() + end, value, hexadecimal ? 16 : 10);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data() + end && value == number) hit(offset);
        }
        if (text[offset] == '\n') ++line;
    }
}

} // namespace

ObjectDeletionAssessment AssessObjectDeletion(
    const ProjectReferenceInputs& inputs,
    const ObjectData::ObjectKey& subject,
    std::span<const ScriptSourceInput> suppliedScripts,
    const ObjectDeletionPrebuilt& prebuilt,
    std::span<const ObjectData::ObjectKey> together) {
    ObjectDeletionAssessment result;
    result.subject = subject;

    if (subject.rawcode.size() != 4
        || std::find(kObjectTypes.begin(), kObjectTypes.end(), subject.type) == kObjectTypes.end()) {
        AddReason(result, "invalid-subject", "object", "对象类型或四字节 ID 无效，无法进行删除审计。");
    }

    std::size_t targetCount = 0;
    bool customTarget = false;
    for (const auto& source : inputs.objects) {
        if (source.type != subject.type) continue;
        for (const auto& record : source.records) {
            if (record.key != subject) continue;
            ++targetCount;
            customTarget = record.parentRawcode.has_value();
        }
    }
    if (targetCount != 1) {
        AddReason(result, "target-not-unique", "object",
            targetCount == 0 ? "当前物编输入没有目标对象。" : "目标对象在物编输入中重复，无法确定删除范围。");
    } else if (!customTarget) {
        AddReason(result, "original-object", "object",
            "原版对象不能删除；只能清除地图中的字段覆盖。");
    }

    if (inputs.map == nullptr) {
        AddReason(result, "map-unavailable", "map", "地图数据未载入，无法检查放置实例。");
    }
    const MapDocument emptyMap = MapDocument::FromMembers({});
    std::optional<ObjectData::ObjectReferenceIndex> ownIndex;
    if (!prebuilt.objects) ownIndex.emplace(ObjectData::ObjectReferenceIndex::Build(
        inputs.objects, inputs.map != nullptr ? *inputs.map : emptyMap, inputs.schema));
    const auto& staticIndex = prebuilt.objects ? *prebuilt.objects : *ownIndex;
    result.objectReferences = staticIndex.Find(subject);
    const auto goesToo = [&](const ObjectData::IndexedObjectReference& reference) {
        return reference.ownerObject && (*reference.ownerObject == subject
            || std::find(together.begin(), together.end(), *reference.ownerObject) != together.end());
    };
    std::erase_if(result.objectReferences.definite, goesToo);
    std::erase_if(result.objectReferences.possible, goesToo);
    result.coverage.assign(staticIndex.Coverage().begin(), staticIndex.Coverage().end());
    for (const auto& coverage : result.coverage) {
        if (coverage.state == ObjectData::ReferenceInputState::Ready) continue;
        AddReason(result, "source-incomplete", coverage.memberName,
            coverage.detail.empty() ? "来源缺失或未完整解析，不能证明没有引用。" : coverage.detail);
    }

    if (!result.objectReferences.possible.empty()) {
        const auto& first = result.objectReferences.possible.front();
        AddReason(result, "possible-object-reference", first.memberName,
            "对象 ID 出现在目标类型不确定的字段或放置实例中：" + first.location);
    }

    std::vector<ComputedIdPlace> computed;
    if (inputs.triggers == nullptr) {
        AddReason(result, "triggers-unavailable", "war3map.wtg/wct",
            "触发器文档未载入，无法检查 GUI 参数和自定义文本。");
    } else {
        const auto& triggers = *inputs.triggers;
        if (!triggers.HasTrustedSourceSeal()) {
            AddReason(result, "trigger-source-unverified", "war3map.wtg/wct",
                "触发器输入没有可信来源记录，不能认定已完整解析。");
        }
        if (!triggers.wct.customCode.text.empty()) {
            AddReason(result, "wct-custom-code", "war3map.wct",
                "地图包含 WCT 自定义代码，当前索引不解析其中的对象引用。");
            ScanScriptText(result, triggers.wct.customCode.text, "war3map.wct:header");
            ScanComputedObjectIds(triggers.wct.customCode.text, "war3map.wct:header", computed);
        }
        for (const auto& trigger : triggers.triggers) {
            if (trigger.customTextFlag == 0 && trigger.customText.text.empty()) continue;
            AddReason(result, "trigger-custom-text", "war3map.wct",
                "触发器包含自定义文本，当前索引不解析其中的对象引用。");
            const auto place = "war3map.wct:trigger:" + std::to_string(trigger.id);
            ScanScriptText(result, trigger.customText.text, place);
            ScanComputedObjectIds(trigger.customText.text, place, computed);
        }
        if (prebuilt.computedIds) computed.insert(computed.begin(), prebuilt.computedIds->begin(), prebuilt.computedIds->end());
        else if (inputs.catalog) {
            auto found = FindComputedObjectIds(triggers, *inputs.catalog, subject.type);
            computed.insert(computed.begin(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        }
        const auto tokens = std::array<std::string, 1>{subject.rawcode};
        std::optional<ProjectReferenceIndex> ownProjectIndex;
        if (!prebuilt.project) ownProjectIndex.emplace(ProjectReferenceIndex::Build(inputs));
        const auto& projectIndex = prebuilt.project ? *prebuilt.project : *ownProjectIndex;
        for (const Usage* usage : projectIndex.UsagesOf(tokens)) {
            if (usage->module == UsageModule::Triggers || usage->module == UsageModule::Variables) {
                result.untypedGuiReferences.push_back(*usage);
            }
        }
        if (!result.untypedGuiReferences.empty()) {
            AddReason(result, "untyped-gui-reference", "war3map.wtg",
                "GUI 参数或变量初值包含此 ID，但当前索引不能证明目标对象类型。");
        }
    }

    if (inputs.catalog == nullptr) {
        AddReason(result, "ui-catalog-unavailable", "ui",
            "函数目录未载入，不能确定 GUI 参数和返回值类型。");
    }
    std::set<std::string> scriptNames;
    for (const auto& script : suppliedScripts) {
        if (script.name.empty()) {
            AddReason(result, "script-source-unnamed", "script",
                "提供的脚本缺少来源名称，无法定位候选引用。");
        } else if (!scriptNames.insert(script.name).second) {
            AddReason(result, "script-source-duplicate", script.name,
                "同名脚本来源重复，无法认定来源清单唯一。");
        }
        if (script.bytes.empty()) {
            AddReason(result, "script-source-empty", script.name,
                "脚本来源没有可检查的字节。");
            continue;
        }
        const std::string_view text(reinterpret_cast<const char*>(script.bytes.data()), script.bytes.size());
        const auto name = script.name.empty() ? std::string("<unnamed-script>") : script.name;
        ScanScriptText(result, text, name);
        ScanComputedObjectIds(text, name, computed);
    }
    if (result.scriptHintCount != 0) {
        AddReason(result, "possible-script-reference", "script",
            "脚本文本出现目标 ID；可能位于代码、字符串或注释，需语义检查。");
    }
    if (result.scriptHintCount > result.scriptHints.size()) {
        AddReason(result, "script-hints-truncated", "script",
            "可疑脚本位置过多，结果只展开前 32 处。");
    }
    result.computedIdCount = computed.size();
    if (computed.size() > kMaxDisplayedEvidence) computed.resize(kMaxDisplayedEvidence);
    result.computedIds = std::move(computed);
    if (result.computedIdCount != 0) {
        AddReason(result, "dynamic-gui-value", "war3map.wtg/wct",
            "有触发器或代码在运行时才算出物体编号，看不出会不会用到这个物体。");
    }
    if (result.computedIdCount > result.computedIds.size()) {
        AddReason(result, "dynamic-values-truncated", "war3map.wtg/wct",
            "运行时算出编号的地方过多，结果只展开前 32 处。");
    }
    // ProjectReferenceInputs 没有 war3map.j、导入脚本及脚本构建来源的完整性证明。
    // 即使所有可见静态来源为 Ready 且零命中，也不能由此推导出可删除。
    AddReason(result, "script-source-unverified", "war3map.j",
        suppliedScripts.empty()
            ? "未提供完整且可信的 JASS/扩展脚本来源及动态 ID 分析。"
            : "已定位所提供脚本中的候选文本，但尚未证明脚本清单完整或动态 ID 的语义。");

    if (!result.objectReferences.definite.empty()) {
        const auto& first = result.objectReferences.definite.front();
        AddReason(result, "definite-object-reference", first.memberName,
            "已确认目标对象被引用：" + first.location);
        result.disposition = ObjectDeletionDisposition::BlockedReferences;
    } else {
        result.disposition = ObjectDeletionDisposition::BlockedUnknown;
    }
    return result;
}

} // namespace War3Map::Services
