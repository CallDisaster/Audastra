#pragma once

#include "War3MapCore/Services/ComputedObjectIds.h"
#include "War3MapCore/Services/ProjectReferenceIndex.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Services {

// 当前服务只做删除前判断，不签发 DeletionAuditToken。Eligible 保留给将来能证明
// JASS/WCT、动态取值和全部地图成员均已扫描的审计实现；当前输入模型无法证明这些条件。
enum class ObjectDeletionDisposition : std::uint8_t {
    BlockedReferences,
    BlockedUnknown,
    Eligible,
};

struct ObjectDeletionReason {
    std::string code;
    std::string source;
    std::string message;
};

// 可由归档层提供实际脚本字节，以展示可疑位置。名称与字节都不声明清单完整，
// 即使所有提供的脚本没有匹配，也不能据此授权删除。
struct ScriptSourceInput {
    std::string name;
    std::span<const std::byte> bytes;
};

struct ScriptReferenceHint {
    std::string source;
    std::size_t byteOffset = 0;
    std::size_t line = 1;
};

// 调用方在同一份工程内容上已经建好的结果；不给的现场建。
struct ObjectDeletionPrebuilt {
    const ObjectData::ObjectReferenceIndex* objects = nullptr;
    const ProjectReferenceIndex* project = nullptr;
    const std::vector<ComputedIdPlace>* computedIds = nullptr; // 触发器参数那一部分，按对象类型
};

struct ObjectDeletionAssessment {
    ObjectData::ObjectKey subject;
    ObjectDeletionDisposition disposition = ObjectDeletionDisposition::BlockedUnknown;
    // 类型明确的静态引用可直接阻断删除；类型不明确与 GUI 记号只能作为未确定来源。
    ObjectData::ObjectReferenceMatches objectReferences;
    std::vector<Usage> untypedGuiReferences;
    std::vector<ObjectData::ReferenceInputCoverage> coverage;
    // 脚本是文字候选位置，可能位于注释/字符串；不是语义解析的确定引用。
    std::vector<ScriptReferenceHint> scriptHints;
    std::size_t scriptHintCount = 0;
    // 运行时才算出编号的地方：看不出会不会用到这个物体，列给作者看。
    std::vector<ComputedIdPlace> computedIds;
    std::size_t computedIdCount = 0;
    std::vector<ObjectDeletionReason> reasons;
};

// 从实际工程输入重新计算，不接受外部声称已扫描完成的位掩码。
// 无论静态索引是否零命中，当前 ProjectReferenceInputs 均不携带可信的脚本来源/动态值证明，
// suppliedScripts 仅供定位候选文本，不能证明脚本清单或动态表达式完整。
// 因此此实现只能返回 BlockedReferences 或 BlockedUnknown，绝不将结果用于取得删除令牌。
// together：这一次一起删掉的物体。它自己和它们的字段也跟着没了，里面的引用不算还在用。
[[nodiscard]] ObjectDeletionAssessment AssessObjectDeletion(
    const ProjectReferenceInputs& inputs,
    const ObjectData::ObjectKey& subject,
    std::span<const ScriptSourceInput> suppliedScripts = {},
    const ObjectDeletionPrebuilt& prebuilt = {},
    std::span<const ObjectData::ObjectKey> together = {});

} // namespace War3Map::Services
