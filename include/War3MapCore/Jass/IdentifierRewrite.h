#pragma once

#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Text/SourceEncoding.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Jass {

struct IdentifierRewriteLimits {
    std::size_t maxInputBytes = kScriptBytes;
    std::size_t maxOutputBytes = kScriptTotalBytes;
    std::size_t maxTokens = kScriptTokens;
    std::size_t maxMappings = kScriptNames;
    std::size_t maxReferences = kScriptTokens;
};

struct IdentifierRewriteRequest {
    std::string_view text;
    std::optional<Text::SourceEncoding> encoding; // 必须显式声明，不猜测/默认UTF-8。
    std::string sourceName;                       // 仅报告位置。
    std::string expectedInputSha256;              // 必须绑定本次完整文本。
    IdentifierRewriteLimits limits;
};

// 根级JASS或完整语句片段的精确标识符改写。字符串、注释和原始排版保持原字节。
// 不解释宏/vJass作用域；局部遮蔽、动态分发及不完整语法明确拒绝。
struct ExactIdentifierMapping { std::string before, after; };
struct ExactIdentifierDeclaration {
    std::string name;
    std::uint32_t offset = 0, line = 0;
    bool function = false, local = false, initializer = false;
};
struct ExactIdentifierResult {
    std::string text;
    std::vector<ExactIdentifierDeclaration> declarations;
    std::size_t replacements = 0;
};
[[nodiscard]] Result<ExactIdentifierResult> RewriteExactIdentifiers(
    const IdentifierRewriteRequest& request, std::span<const ExactIdentifierMapping> mappings,
    bool statements = false);

} // namespace War3Map::Jass
