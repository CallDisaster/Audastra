#pragma once
#include "War3MapCore/ScriptLimits.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Lua {
struct ModuleRequire {
    std::string name;
    std::uint32_t line = 0;
    bool dynamic = false;
};
struct EmptyTableInitializer { std::size_t begin = 0, end = 0; };
[[nodiscard]] std::vector<EmptyTableInitializer> FindEmptyTableInitializers(
    std::string_view source, std::string_view variable);
// 词法证据，不执行代码；局部遮蔽和动态表达式不能当作依赖完整性证明。
[[nodiscard]] std::vector<ModuleRequire> ScanModuleRequires(std::string_view source,
    std::size_t maxTokens = kScriptTokens);
struct ExternalCapability { std::string name; std::uint32_t line = 0; };
[[nodiscard]] std::vector<ExternalCapability> ScanExternalCapabilities(std::string_view source);
[[nodiscard]] std::vector<ExternalCapability> ScanLiteralMemberLookups(std::string_view source, std::string_view table);
// 读取解析器能确定的 jass.japi 字面量成员和局部别名。动态键和间接转发无法证明完整性。
struct JapiLookupScan {
    std::vector<ExternalCapability> lookups;
    bool complete = true;
};
[[nodiscard]] JapiLookupScan ScanJapiNativeLookups(std::string_view source,
    std::size_t maxTokens = kScriptTokens);
[[nodiscard]] std::vector<ExternalCapability> ScanLiteralCallArguments(std::string_view source,std::string_view table,std::string_view method);
} // namespace War3Map::Lua
