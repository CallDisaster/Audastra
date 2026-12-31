#include "War3MapCore/Script/MapTestToolchain.h"

#include "../Jass/JassCheckBudget.h"
#include "../Jass/JassLexer.h"
#include "../Jass/JassParser.h"
#include "../Core/Mpq/MpqCrypt.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Jass/JassChecker.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/IO/FileVersion.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/Services/ClassicLuaMapSources.h"
#include "War3MapCore/Lua/LuaSyntax.h"
#include "War3MapCore/Runtime/LuaModuleNames.h"
#include "War3MapCore/Runtime/LuaObjectSnapshot.h"
#include "War3MapCore/Lua/LuaModuleScan.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Text/TextUtil.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "RuntimePeInspection.h"
#include "MapTestPluginRuntime.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>

#include <windows.h>

namespace War3Map::Script {
namespace {
constexpr std::size_t kPeBudget = 32u * 1024u * 1024u;
// 版本核对读的符号：C++ 修饰名可以很长；导出名、按名字导入的函数各自有总数上限。
constexpr unsigned kSymbolBytes = 4096;
constexpr std::uint32_t kExportNameLimit = 65536;
constexpr std::size_t kImportSymbolLimit = 65536;
using LaunchPlan = Services::MapTestLaunchPlan;
using namespace Jass::detail;

template<class T> Result<T> Failure(std::string code, std::string message) {
    return Result<T>::Failure("Map.Test.Runtime", std::move(code), std::move(message));
}
std::string_view View(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// 语法不对的脚本游戏自己也载不进去（1.27a 试过：退回主菜单，或者编译时就崩溃）；写明是哪个函数，作者才找得到是哪个触发器。
std::string SyntaxMessage(std::string_view name, std::string_view function, const SyntaxError& error) {
    return std::string(name) + ":" + std::to_string(error.line) + (function.empty() ? " " : " 函数 " + DiagnosticText(function, 96) + "：")
        + std::string(Text::HeadUtf8(error.message, 180)) + "。游戏载入这样的脚本会退回主菜单或直接崩溃，所以没有启动。";
}

// 仅识别实际已编译的 JASS 结构；函数名来自声明/调用树，不按 JAPI 前缀猜测。
Result<ProgramFile> ParseScript(std::string_view text, std::string_view name) {
    if (text.size() > kScriptBytes || text.empty())
        return Failure<ProgramFile>("MAP_TEST_SCRIPT_BUDGET", std::string(name) + " 为空或超过 128 MiB。");
    const auto bomBytes = text.starts_with("\xEF\xBB\xBF") ? 3u : 0u;
    text.remove_prefix(bomBytes);
    const auto malformed = [&](std::size_t offset, std::string detail) {
        const auto line = 1 + std::count(text.begin(), text.begin() + (std::min)(offset, text.size()), '\n');
        auto result = Failure<ProgramFile>("MAP_TEST_SCRIPT_MALFORMED", std::string(name) + ":"
            + std::to_string(line) + "（字节 " + std::to_string(offset + bomBytes) + "）" + std::move(detail));
        result.diagnostics.back().origin = OriginSpan{IO::PathFromUtf8(name), offset + bomBytes, 1, {}};
        return result;
    };
    const auto control = text.find_first_of(std::string_view("\0\x1a", 2));
    if (control != std::string_view::npos)
        return malformed(control, "包含 NUL 或 Ctrl-Z 控制字节，不能截断脚本后启动。");
    // 这里检查的是保存后最终JASS，复用保存CheckJass的字节词法规则。
    // 历史自定义脚本的UTF-8/GBK注释、字符串和fourCC可混合；不猜整篇编码或改写字节。
    // 实际代码仍只接受共享lexer识别的记号，文本中的假调用不参与运行时分类。
    auto bounded = LexJassBounded(text, LexOptions{false, true}, kScriptTokens);
    if (!bounded.Succeeded()) {
        auto result = Failure<ProgramFile>("MAP_TEST_SCRIPT_BUDGET", std::string(name) + " 的词法记号超过有界检查预算，读取已停止。");
        for (auto& diagnostic : bounded.diagnostics) {
            if (diagnostic.origin) {
                diagnostic.origin->source = IO::PathFromUtf8(name);
                diagnostic.origin->offset += bomBytes;
            }
        }
        result.diagnostics.insert(result.diagnostics.begin(), bounded.diagnostics.begin(), bounded.diagnostics.end());
        return result;
    }
    auto tokens = std::move(*bounded.value);
    std::size_t groups = 0, blocks = 0, prefixes = 0;
    for (const auto& token : tokens) {
        if (token.kind == TokenKind::String && !ValidStringEscapes(token.text))
            return malformed(token.offset, "字符串含无效转义。");
        if (token.kind == TokenKind::Rawcode) {
            std::size_t length = 0;
            for (std::size_t i = 1; i + 1 < token.text.size(); ++i) {
                if (token.text[i] == '\\') ++i;
                ++length;
            }
            if (length != 1 && length != 4)
                return malformed(token.offset, "rawcode 必须含 1 或 4 个原字节字符（转义计一个），与保存校验一致。");
        }
        if (token.kind == TokenKind::Invalid)
            return malformed(token.offset, "含无效代码记号或未闭合的字符串/rawcode。");
        if (token.kind == TokenKind::Pragma && token.text.starts_with("//!"))
            return malformed(token.offset, "仍含未展开的编译指令，请先重建地图脚本。");
        if (token.IsOperator("(") || token.IsOperator("[")) ++groups;
        if ((token.IsOperator(")") || token.IsOperator("]")) && groups) --groups;
        if (token.Is(Keyword::If) || token.Is(Keyword::Loop)) ++blocks;
        if ((token.Is(Keyword::EndIf) || token.Is(Keyword::EndLoop)) && blocks) --blocks;
        prefixes = token.Is(Keyword::Not) || token.IsOperator("+") || token.IsOperator("-") ? prefixes + 1 : 0;
        if (groups > 64 || blocks > 64 || prefixes > 64)
            return Failure<ProgramFile>("MAP_TEST_SCRIPT_BUDGET", std::string(name) + " 的语法嵌套超过 64 层。");
    }
    auto parsed = ParseProgram(std::move(tokens));
    if (!parsed.errors.empty()) return Failure<ProgramFile>("MAP_TEST_SCRIPT_MALFORMED", SyntaxMessage(name, {}, parsed.errors.front()));
    return Result<ProgramFile>::Success(std::move(parsed));
}

struct Symbols {
    std::set<std::string, std::less<>> declared, natives, functions, calls;
};
Status CollectSymbols(const ProgramFile& file, std::string_view name, Symbols& symbols) {
    const auto addCalls = [&](const SyntaxPool& pool) {
        for (const auto& expression : pool.expressions) {
            if (expression.kind == ExprKind::Call || expression.kind == ExprKind::FunctionRef)
                symbols.calls.emplace(expression.text);
        }
    };
    for (const auto& native : file.natives) {
        if (!symbols.declared.emplace(native.name).second)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_MALFORMED", std::string(name) + " 含重复的 native 或函数声明。");
        symbols.natives.emplace(native.name);
    }
    for (const auto& function : file.functions) {
        if (!symbols.declared.emplace(function.name).second)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_MALFORMED", std::string(name) + " 含重复的 native 或函数声明。");
        symbols.functions.emplace(function.name);
        const auto body = ParseFunctionBody(file.tokens, function);
        if (!body.errors.empty())
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_MALFORMED", SyntaxMessage(name, function.name, body.errors.front()));
        addCalls(body.pool);
    }
    addCalls(file.globalPool);
    return Status::Ok();
}

struct RuntimeRequirement {
    std::set<std::string, std::less<>> missing;
    Services::ExternalNativeRequirements signatures;
    Services::ExternalNativeRequirements luaNatives;
    std::vector<std::string> luaEntries; // 脚本里 Cheat("exec-lua: ...") 的模块，按出现顺序
    std::vector<std::string> missingLua; // 其中地图里没有文件的
    std::vector<std::string> nonUtf8Lua; // 自带 Lua 环境只接受 UTF-8 正文
    std::set<std::string> luaModules;
    std::vector<std::string> embeddedDlls;
    bool luaNativeBudgetExceeded = false;
    bool unclearLua = false; // 脚本用别的写法启动 Lua：看不出要什么，不能当作用不上运行库
};

std::string RegistrationType(std::string_view type) {
    if (type == "integer") return "I";
    if (type == "real") return "R";
    if (type == "boolean") return "B";
    if (type == "string") return "S";
    if (type == "code") return "C";
    if (type.empty() || type == "nothing") return "V";
    return "H" + std::string(type) + ";";
}

std::string JassStringValue(std::string_view literal) {
    std::string value;
    for (std::size_t i = 1; i + 1 < literal.size(); ++i) {
        if (literal[i] != '\\' || i + 2 >= literal.size()) { value += literal[i]; continue; }
        const char next = literal[++i];
        value += next == 'n' ? '\n' : next == 't' ? '\t' : next == 'r' ? '\r' : next == 'b' ? '\b' : next == 'f' ? '\f' : next;
    }
    return value;
}

// YDWE 约定的手写 Lua 入口：call Cheat("exec-lua: \"模块\"")。只认字面量参数；
// 由变量拼出的命令无法静态确定，不猜测，只记下有这么一句。
Status FindLuaEntries(std::span<const Token> tokens, std::string_view name, RuntimeRequirement& requirement) {
    auto& modules = requirement.luaEntries;
    for (std::size_t i = 0; i + 3 < tokens.size(); ++i) {
        if (tokens[i].kind != TokenKind::Identifier || tokens[i].text != "Cheat" || !tokens[i + 1].IsOperator("(")) continue;
        if (tokens[i + 2].kind != TokenKind::String || !tokens[i + 3].IsOperator(")")) { requirement.unclearLua = true; continue; }
        const auto parsed = Audastra::Runtime32::ParseLuaEntryCommand(JassStringValue(tokens[i + 2].text));
        if (!parsed.recognized) continue;
        if (!parsed.error.empty())
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_ENTRY_INVALID",
                std::string(name) + " 第 " + std::to_string(tokens[i].line) + " 行：" + parsed.error);
        if (std::find(modules.begin(), modules.end(), parsed.module) == modules.end()) modules.push_back(parsed.module);
    }
    return Status::Ok();
}

std::string LowerAscii(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

// 启动前检查手写 Lua：地图里所有 .lua 文件通过 Lua 5.3 语法检查（含 |xxxx| 四字码），
// 出错时指出文件和行，避免进游戏后才发现。入口文件不在图里只记下来：游戏里不过是这一个模块不运行，不挡住测试。
Status CheckHandwrittenLua(const Mpq::MpqArchive& map, const std::vector<Mpq::MpqStrictFileInfo>& files,
    RuntimeRequirement& requirement, bool ownedEngine) {
    std::vector<std::string> names;
    std::set<std::string> seen;
    const auto add = [&](std::string member) {
        if (seen.insert(LowerAscii(member)).second) names.push_back(std::move(member));
    };
    // 自带环境只从地图里读；YDWE 的引擎还会到别处找，入口照样交给它。
    std::erase_if(requirement.luaEntries, [&](const std::string& module) {
        const auto member = Audastra::Runtime32::LuaModuleMember(module);
        if (map.HasFile(member)) { add(member); return false; }
        requirement.missingLua.push_back(module);
        return ownedEngine;
    });
    if (requirement.luaEntries.empty()) return Status::Ok(); // 没有要运行的 Lua，图里别的 .lua 也不会执行
    for (const auto& file : files) {
        if (LowerAscii(file.name) == LowerAscii(std::string(Audastra::Runtime32::kLuaObjectSnapshotMember))) continue;
        if (file.name.size() < 4 || LowerAscii(file.name.substr(file.name.size() - 4)) != ".lua") continue;
        add(file.name);
        if (names.size() > 4096)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_BUDGET", "地图里的 Lua 文件超过 4096 个，测试预检已停止。");
    }
    std::size_t total = 0;
    for (const auto& name : names) {
        auto read = map.ReadFileBounded(name, 4u * 1024u * 1024u);
        if (!read.Succeeded())
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_READ", "地图里的 Lua 文件 " + name + " 损坏或超过 4 MiB。");
        total += read.value->size();
        if (total > 32u * 1024u * 1024u)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_BUDGET", "地图里的 Lua 文件合计超过 32 MiB。");
        const auto text = View(*read.value);
        if (!Audastra::Runtime32::LuaMailboxUtf8(text)) requirement.nonUtf8Lua.push_back(name);
        if (ownedEngine && requirement.nonUtf8Lua.empty() && !requirement.luaNativeBudgetExceeded) {
            const auto lookups = Lua::ScanJapiNativeLookups(text);
            requirement.luaNativeBudgetExceeded = !lookups.complete;
            for (const auto& lookup : lookups.lookups) {
                if (lookup.name.empty() || requirement.luaNatives.contains(lookup.name)) continue;
                if (lookup.name.size() > 128 || requirement.luaNatives.size() >= Services::kExternalDependencyNativeLimit) {
                    requirement.luaNativeBudgetExceeded = true;
                    break;
                }
                if (!Audastra::Runtime32::LuaMailboxUtf8(lookup.name)) {
                    requirement.luaNativeBudgetExceeded = true;
                    continue;
                }
                requirement.luaNatives.try_emplace(lookup.name, "");
            }
        }
        try {
            for (const auto& module : Lua::ScanModuleRequires(text)) if (!module.dynamic && module.name.starts_with("jass.")) {
                if (requirement.luaModules.contains(module.name)) continue;
                if (module.name.size() > 240 || requirement.luaModules.size() >= 256)
                    return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_MODULE_BUDGET", "jass 模块依赖名或数量超过预算。");
                requirement.luaModules.insert(module.name);
            }
        } catch (const std::length_error&) {
            requirement.luaNativeBudgetExceeded = true;
        }
        const auto syntax = Lua::CheckSyntax(text, "@" + name);
        if (syntax.Succeeded()) continue;
        const auto first = syntax.diagnostics.empty() ? Lua::SyntaxDiagnostic{"LUA_SYNTAX", "语法检查未完成。", 0}
            : syntax.diagnostics.front();
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_LUA_SYNTAX",
            "Lua 文件 " + name + " 第 " + std::to_string(first.line) + " 行有语法错误，测试未启动：" + first.message);
    }
    return Status::Ok();
}
struct RuntimeMember { bool present = false; std::vector<std::byte> bytes; };

Status InspectOwnedLuaSources(std::span<const RuntimeMember> members) {
    std::vector<ArchiveExactMemberIdentity> identities;
    for (std::size_t index = 0; index < Services::kClassicLuaGeneratedMembers.size(); ++index) {
        const auto& member = members[index == 0 ? 0 : index + 4];
        ArchiveExactMemberIdentity identity;
        identity.name = Services::kClassicLuaGeneratedMembers[index]; identity.present = member.present;
        if (member.present) {
            const auto hash = Sha256(member.bytes);
            if (!hash.Succeeded()) return {hash.diagnostics};
            identity.byteSize = member.bytes.size(); identity.sha256 = *hash.value;
        }
        identities.push_back(std::move(identity));
    }
    const auto identity = Services::VerifyClassicLuaGeneratedIdentities(identities, members[10].bytes);
    if (!identity.Succeeded()) return identity;
    const auto& settingsMember = members[4];
    const auto settings = settingsMember.present ? MapData::MapSettings::Parse(settingsMember.bytes)
        : Result<MapData::MapSettings>{};
    if (!settings.Succeeded() || settings.value->formatVersion != 25 || !settings.value->HasClassicLayout()
        || settings.value->scriptLanguage != 0)
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_OWN_LUA_CLASSIC_REQUIRED",
            "自有 Lua 测试需要经典 1.27a 的地图信息与 JASS 入口；请使用经典 1.27a + Lua 档案保存。");
    for (std::size_t index = 1; index + 1 < Services::kClassicLuaGeneratedMembers.size(); ++index) {
        const auto& member = members[index + 4];
        const auto name = std::string(Services::kClassicLuaGeneratedMembers[index]);
        if (!member.present || member.bytes.empty())
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_OWN_LUA_SOURCE_MISSING", "经典 Lua 生成模块为空或缺失。");
        const auto syntax = Lua::CheckSyntax(View(member.bytes), "@" + name);
        if (!syntax.Succeeded()) {
            auto result = Status::Failure("Map.Test.Runtime", "MAP_TEST_OWN_LUA_SYNTAX",
                "经典 Lua 模块未通过完整语法检查：" + name);
            for (const auto& diagnostic : syntax.diagnostics)
                result.diagnostics.push_back({DiagnosticSeverity::Error, "Map.Test.Runtime", diagnostic.code,
                    name + ":" + std::to_string(diagnostic.line) + " " + diagnostic.message, std::nullopt});
            return result;
        }
    }
    return Status::Ok();
}

// 持续只读租约绑定同一文件对象；一轮流式SHA后，只读取所选档案的明确成员。
// 不建立编辑会话、不解码模型/贴图/音频，也不再把整张地图读入vector。
class RuntimeMapLease {
public:
    explicit RuntimeMapLease(const std::filesystem::path& path) : path_(path) {
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    }
    ~RuntimeMapLease() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
    RuntimeMapLease(const RuntimeMapLease&) = delete;
    RuntimeMapLease& operator=(const RuntimeMapLease&) = delete;
    Status Verify(std::string_view expected) {
        if (file_ == INVALID_HANDLE_VALUE || GetFileType(file_) != FILE_TYPE_DISK
            || !GetFileInformationByHandle(file_, &before_)
            || before_.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT)
            || before_.nNumberOfLinks != 1)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_FILE", "无法只读锁定普通测试地图文件；未读取脚本或启动游戏。");
        const auto size = (static_cast<std::uint64_t>(before_.nFileSizeHigh) << 32) | before_.nFileSizeLow;
        if (!size || size > 1024ull * 1024 * 1024)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_BUDGET", "测试地图超过 1 GiB 流式核验预算或为空。");
        auto normalized = std::string(expected);
        for (auto& c : normalized) if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
        const auto sha = Sha256Handle(file_);
        if (!sha.Succeeded()) { Status result; result.diagnostics = sha.diagnostics; return result; }
        if (*sha.value != normalized)
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_STALE", "测试地图在核心预检后改变，不能用另一份脚本判断运行时需求。");
        return Unchanged();
    }
    Status Unchanged() const {
        const auto same = [&](const BY_HANDLE_FILE_INFORMATION& info) {
            return info.dwVolumeSerialNumber == before_.dwVolumeSerialNumber
                && info.nFileIndexHigh == before_.nFileIndexHigh && info.nFileIndexLow == before_.nFileIndexLow
                && info.nFileSizeHigh == before_.nFileSizeHigh && info.nFileSizeLow == before_.nFileSizeLow
                && CompareFileTime(&info.ftLastWriteTime, &before_.ftLastWriteTime) == 0
                && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT))
                && info.nNumberOfLinks == 1;
        };
        BY_HANDLE_FILE_INFORMATION current{}, named{};
        const auto pathHandle = CreateFileW(path_.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        const bool valid = GetFileInformationByHandle(file_, &current) && same(current)
            && pathHandle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(pathHandle, &named) && same(named);
        if (pathHandle != INVALID_HANDLE_VALUE) CloseHandle(pathHandle);
        return valid ? Status::Ok() : Status::Failure("Map.Test.Runtime", "MAP_TEST_SCRIPT_STALE",
            "测试地图路径或已锁定文件身份发生变化，预检已停止。");
    }
    HANDLE Get() const { return file_; }
    std::uint64_t Size() const { return (static_cast<std::uint64_t>(before_.nFileSizeHigh) << 32) | before_.nFileSizeLow; }
private:
    std::filesystem::path path_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION before_{};
};

Result<RuntimeRequirement> InspectMapRuntime(const Services::MapTestArtifact& artifact,
    const Services::MapTestProgress& progress) {
    RuntimeMapLease lease(artifact.testMap);
    const auto verified = lease.Verify(artifact.testMapSha256);
    if (!verified.Succeeded()) return {std::nullopt, verified.diagnostics};
    Mpq::MpqOpenLimits openLimits;
    openLimits.maxArchivePrefixBytes = 16u * 1024u * 1024u;
    openLimits.maxDeclaredArchiveBytes = 1024ull * 1024 * 1024;
    openLimits.maxStrictMemberCount = 65536;
    auto map = Mpq::MpqArchive::OpenReadOnlyHandle(lease.Get(), artifact.testMap, openLimits);
    if (!map.Succeeded()) return {std::nullopt, std::move(map.diagnostics)};
    auto structure = map.value->ListFilesStrict();
    if (!structure.Succeeded() && std::any_of(structure.diagnostics.begin(), structure.diagnostics.end(), [](const auto& item) {
            return item.code == "ANONYMOUS_BLOCK_REJECTED";
        })) structure = map.value->ListFilesPreservingOpaque();
    if (!structure.Succeeded()) return {std::nullopt, structure.diagnostics};
    // 暴雪自带图的文件尾有一块官方签名。测试副本逐字节相同，签名照样有效，和存盘时一样认它。
    if (lease.Size() != map.value->ArchivePrefixSize() + map.value->DeclaredArchiveSize() + map.value->StrongSignatureSize())
        return Failure<RuntimeRequirement>("ARCHIVE_TRAILING_DATA", "地图归档声明范围外存在未识别数据，测试预检已停止。");
    if (progress) progress("read-scripts");
    std::vector<std::string> names{"war3map.j", "scripts\\war3map.j", "war3map.lua", "scripts\\war3map.lua", "war3map.w3i"};
    if (artifact.useOwnedLuaRuntime)
        for (std::size_t index = 1; index < Services::kClassicLuaGeneratedMembers.size(); ++index)
            names.emplace_back(Services::kClassicLuaGeneratedMembers[index]);
    // 匿名块未经过listfile的明确名字检查；复用CaptureExactMembers的hash/标志门禁，
    // 仅核对本档案的明确成员，不枚举或解码其他资源。
    const auto hashes = map.value->HashTableEntries();
    const auto blocks = map.value->BlockTableEntries();
    const auto& crypt = Mpq::MpqCrypt::Instance();
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> queriedHashes;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (!queriedHashes.emplace(std::pair{crypt.HashString(names[i], Mpq::MpqCrypt::HashType::NameA),
                crypt.HashString(names[i], Mpq::MpqCrypt::HashType::NameB)}, i).second)
            return Failure<RuntimeRequirement>("EXACT_MEMBER_HASH_CONFLICT", "不同明确来源名字具有相同的 MPQ hash 对。");
    }
    std::vector<std::uint32_t> queriedBlocks(names.size(), Mpq::kMpqHashEmpty);
    for (const auto& hash : hashes) {
        if (hash.blockIndex == Mpq::kMpqHashEmpty || hash.blockIndex == Mpq::kMpqHashDeleted) continue;
        const auto wanted = queriedHashes.find({hash.name1, hash.name2});
        if (wanted != queriedHashes.end()) queriedBlocks[wanted->second] = hash.blockIndex;
    }
    constexpr auto knownFlags = Mpq::kFileImplode | Mpq::kFileCompress | Mpq::kFileEncrypted |
        Mpq::kFileFixKey | Mpq::kFilePatch | Mpq::kFileSingleUnit | Mpq::kFileSectorCrc | Mpq::kFileExists;
    std::vector<RuntimeMember> members(names.size());
    std::size_t luaRemaining = 32u * 1024u * 1024u;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto blockIndex = queriedBlocks[i];
        const bool present = map.value->HasFile(names[i]);
        if (present != (blockIndex != Mpq::kMpqHashEmpty))
            return Failure<RuntimeRequirement>("EXACT_MEMBER_HASH_UNREACHABLE",
                std::string("明确来源的名字 hash 存在但桶链不可达：") + names[i]);
        if (!present) continue;
        const auto& block = blocks[blockIndex]; // 全局结构检查已验证每个有效hash的块边界。
        if ((block.flags & ~knownFlags) != 0 ||
            ((block.flags & Mpq::kFileFixKey) != 0 && (block.flags & Mpq::kFileEncrypted) == 0) ||
            ((block.flags & Mpq::kFileImplode) != 0 && (block.flags & Mpq::kFileCompress) != 0))
            return Failure<RuntimeRequirement>("FILE_FLAGS_UNSUPPORTED",
                std::string("明确来源块标志不受支持：") + names[i]);
        if ((block.flags & Mpq::kFilePatch) != 0)
            return Failure<RuntimeRequirement>("EXACT_MEMBER_ENCODING_UNSUPPORTED",
                std::string("明确来源为未支持的增量补丁：") + names[i]);
        // 自有 Lua 与实际宿主保持单模块4MiB、总32MiB，W3I和清单独立有界。
        const auto maximum = i == 10 ? std::size_t{8192} : i >= 5 ? (std::min)(luaRemaining, std::size_t{4u * 1024u * 1024u})
            : artifact.useOwnedLuaRuntime && i == 4 ? std::size_t{1024u * 1024u} : kScriptBytes;
        auto read = map.value->ReadFileBounded(names[i], maximum);
        if (!read.Succeeded()) return Failure<RuntimeRequirement>("MAP_TEST_SCRIPT_BUDGET",
            "地图脚本、信息或清单成员损坏、不可读或超过对应运行时读取预算，测试已停止。");
        members[i].present = true; members[i].bytes = std::move(*read.value);
        if (i >= 5 && i < 10) luaRemaining -= members[i].bytes.size();
    }
    if (artifact.useOwnedLuaRuntime) {
        const auto sources = InspectOwnedLuaSources(members);
        if (!sources.Succeeded()) return {std::nullopt, sources.diagnostics};
    }
    int language = 0;
    if (members[4].present) {
        const auto settings = MapData::MapSettings::Parse(members[4].bytes);
        if (!settings.Succeeded())
            return Failure<RuntimeRequirement>("MAP_TEST_SETTINGS_MALFORMED", "地图信息损坏，无法确定测试脚本语言。");
        language = settings.value->scriptLanguage;
        if (language != 0 && language != 1)
            return Failure<RuntimeRequirement>("MAP_TEST_SCRIPT_LANGUAGE", "地图脚本语言未受支持，不能猜测启动运行时。");
    } else if (!members[0].present && !members[1].present && (members[2].present || members[3].present)) language = 1;
    const auto index = language == 1 ? (members[2].present ? 2u : 3u) : (members[0].present ? 0u : 1u);
    if (!members[index].present || members[index].bytes.empty())
        return Failure<RuntimeRequirement>("MAP_TEST_SCRIPT_MISSING", "图里没有游戏脚本，开不了局。在编辑器里打开这张图按 Ctrl+S，会重新生成。");
    RuntimeRequirement requirement;
    for (const auto& file : *structure.value)
        if (LowerAscii(file.name).ends_with(".dll")) requirement.embeddedDlls.push_back(file.name);
    if (language == 1) {
        // 该经典独立档案没有原生 Lua 执行器。旧插件观察 JASS，并读取 script/war3map.lua；
        // 不能把根 war3map.lua 的现代原生格式误当作配置六个 DLL 后即可执行。
        if (std::find(members[index].bytes.begin(), members[index].bytes.end(), std::byte{0}) != members[index].bytes.end())
            return Failure<RuntimeRequirement>("MAP_TEST_SCRIPT_MALFORMED", "Lua 地图脚本包含 NUL，不能作为完整源码执行。");
        return Failure<RuntimeRequirement>("MAP_TEST_LUA_CLIENT_UNSUPPORTED",
            "当前经典客户端的独立测试支持 JASS/JAPI；此 Lua 地图需要支持原生 Lua 的客户端或专用测试适配，不能仅配置六个扩展 DLL。原图与当前编辑保持。");
    }
    auto game = Game::GameDataSource::MountStrict(artifact.gameRoot);
    if (!game.Succeeded()) return {std::nullopt, std::move(game.diagnostics)};
    const auto read = [&](const char* file) {
        const std::string scripts = std::string("scripts\\") + file;
        return game.value->ReadFileBounded(game.value->HasFile(scripts) ? scripts : file, kScriptBytes);
    };
    auto common = read("common.j");
    if (!common.Succeeded())
        return Failure<RuntimeRequirement>("MAP_TEST_GAME_SCRIPTS", "无法完整读取所选游戏的 common.j，不能确定原生接口。");
    auto blizzard = read("blizzard.j");
    if (!blizzard.Succeeded())
        return Failure<RuntimeRequirement>("MAP_TEST_GAME_SCRIPTS", "无法完整读取所选游戏的 blizzard.j，不能确定原生接口。");
    if (progress) progress("check-script");
    auto commonFile = ParseScript(View(*common.value), "game/common.j");
    auto blizzardFile = ParseScript(View(*blizzard.value), "game/blizzard.j");
    auto mapFile = ParseScript(View(members[index].bytes), names[index]);
    for (const auto* parsed : {&commonFile, &blizzardFile, &mapFile})
        if (!parsed->Succeeded()) return {std::nullopt, parsed->diagnostics};
    Symbols base, original, mapSymbols;
    for (const auto& [file, name, output] : {
            std::tuple{&*commonFile.value, "game/common.j", &base},
            std::tuple{&*blizzardFile.value, "game/blizzard.j", &original},
            std::tuple{&*mapFile.value, names[index].c_str(), &mapSymbols}}) {
        const auto collected = CollectSymbols(*file, name, *output);
        if (!collected.Succeeded()) return {std::nullopt, collected.diagnostics};
    }
    if (!mapSymbols.functions.contains("main") || !mapSymbols.functions.contains("config"))
        return Failure<RuntimeRequirement>("MAP_TEST_SCRIPT_ENTRYPOINT", "图里的游戏脚本不完整，没有 main 或 config，开不了局。在编辑器里打开这张图按 Ctrl+S，会重新生成。");
    for (const auto& name : mapSymbols.natives)
        if (!base.natives.contains(name)) requirement.missing.emplace(name);
    for (const auto& native : mapFile.value->natives) if (requirement.missing.contains(native.name)) {
        std::string signature = "(";
        for (const auto& parameter : native.params) signature += RegistrationType(parameter.type);
        signature += ")" + RegistrationType(native.returns);
        requirement.signatures.emplace(native.name, std::move(signature));
    }
    std::vector<std::string> undeclared; // 图里没有声明、这个游戏的脚本库里也没有的
    for (const auto& name : mapSymbols.calls)
        if (!mapSymbols.declared.contains(name) && !base.declared.contains(name) && !original.declared.contains(name)) {
            requirement.missing.emplace(name);
            undeclared.emplace_back(name);
        }
    const auto version = IO::ReadFileVersion(artifact.gameRoot / L"Game.dll");
    const bool withoutHashtables = version && *version < IO::FileVersion{1, 24}; // 哈希表这一批函数从 1.24 才有
    // 只换了 Game.dll、没有换补丁包的，什么图都退回主菜单，游戏也不说原因：脚本库比游戏新，声明着游戏没有的函数；
    // 比游戏旧，过不了 1.24 起的返回类型检查。图里自己带着脚本库的不归它管。
    const bool withHashtables = base.natives.contains("InitHashtable");
    if (version && withHashtables == withoutHashtables && !map.value->HasFile("scripts\\common.j"))
        return Failure<RuntimeRequirement>("MAP_TEST_GAME_MIXED", "Game.dll 是 " + IO::VersionText(*version) + "，脚本库 common.j 却是 1.24 以"
            + (withHashtables ? "后" : "前") + "的，多半是 war3patch.mpq 没有一起换。这样什么图都开不了局，请把这个游戏目录里的文件整套换成同一个版本。");
    // 更老的游戏跑不了用到它们的图，装扩展也没有用，进图时也不会说原因。
    if (!undeclared.empty() && withoutHashtables)
        return Failure<RuntimeRequirement>("MAP_TEST_GAME_TOO_OLD", "图里的脚本用到 " + undeclared.front()
            + (undeclared.size() > 1 ? " 等 " + std::to_string(undeclared.size()) + " 个函数" : std::string())
            + "，设置里选的魔兽是 " + IO::VersionText(*version) + "，里面没有。哈希表这类函数从 1.24 才有，请换成 1.24 到 1.27 的魔兽。");
    // 生成模式（经典 T→Lua）的模块已由 InspectOwnedLuaSources 核对；这里只处理作者手写的 exec-lua 入口。
    if (!artifact.useOwnedLuaRuntime) {
        const auto entries = FindLuaEntries(mapFile.value->tokens, names[index], requirement);
        if (!entries.Succeeded()) return {std::nullopt, entries.diagnostics};
        if (!requirement.luaEntries.empty()) {
            if (progress) progress("check-lua");
            const auto lua = CheckHandwrittenLua(*map.value, *structure.value, requirement,
                artifact.handwrittenLuaEngine == Services::MapTestLuaEngine::Owned);
            if (!lua.Succeeded()) return {std::nullopt, lua.diagnostics};
        }
    }
    const auto unchanged = lease.Unchanged();
    if (!unchanged.Succeeded()) return {std::nullopt, unchanged.diagnostics};
    return Result<RuntimeRequirement>::Success(std::move(requirement));
}

bool OrdinaryAbsoluteFile(const std::filesystem::path& path) {
    if (!path.is_absolute()) return false;
    auto current = path;
    while (!current.empty()) {
        const auto attrs = GetFileAttributesW(current.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        const auto parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

// PE 仅按有界字节解析。预检不会 LoadLibrary、触发 DllMain 或执行任何插件。
class PeBytes {
public:
    explicit PeBytes(std::span<const std::byte> bytes) : bytes_(bytes) {}
    bool Fits(std::size_t offset, std::size_t count) const { return offset <= bytes_.size() && count <= bytes_.size() - offset; }
    std::uint16_t U16(std::size_t at) const {
        return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes_[at]) | (std::to_integer<unsigned>(bytes_[at + 1]) << 8));
    }
    std::uint32_t U32(std::size_t at) const { return static_cast<std::uint32_t>(U16(at)) | (static_cast<std::uint32_t>(U16(at + 2)) << 16); }
    bool Header(bool dll) {
        if (!Fits(0, 64) || U16(0) != 0x5a4d) return false;
        const auto pe = static_cast<std::size_t>(U32(60));
        if (pe < 64 || !Fits(pe, 24) || U32(pe) != 0x00004550 || U16(pe + 4) != 0x014c) return false;
        const auto flags = U16(pe + 22);
        if (!(flags & 0x0002) || static_cast<bool>(flags & 0x2000) != dll) return false;
        sections_ = U16(pe + 6); optional_ = pe + 24; optionalBytes_ = U16(pe + 20);
        if (!sections_ || sections_ > 96 || optionalBytes_ < 104 || !Fits(optional_, optionalBytes_) || U16(optional_) != 0x010b) return false;
        sectionTable_ = optional_ + optionalBytes_;
        if (!Fits(sectionTable_, static_cast<std::size_t>(sections_) * 40)) return false;
        headers_ = U32(optional_ + 60);
        if (headers_ < sectionTable_ + static_cast<std::size_t>(sections_) * 40 || !Fits(0, headers_)) return false;
        for (unsigned i = 0; i < sections_; ++i) {
            const auto section = sectionTable_ + static_cast<std::size_t>(i) * 40;
            if (!Fits(U32(section + 20), U32(section + 16))) return false;
        }
        return true;
    }
    std::optional<std::size_t> Rva(std::uint32_t address, std::size_t count) const {
        if (address < headers_ && count <= headers_ - address && Fits(address, count)) return address;
        for (unsigned i = 0; i < sections_; ++i) {
            const auto section = sectionTable_ + static_cast<std::size_t>(i) * 40;
            const auto start = U32(section + 12), rawBytes = U32(section + 16), raw = U32(section + 20);
            if (address < start) continue;
            const auto delta = static_cast<std::uint64_t>(address) - start;
            if (delta <= rawBytes && count <= rawBytes - delta && delta + raw <= std::numeric_limits<std::size_t>::max()
                && Fits(static_cast<std::size_t>(delta + raw), count)) return static_cast<std::size_t>(delta + raw);
        }
        return {};
    }
    std::optional<std::string> Name(std::uint32_t address, unsigned limit = 256) const {
        std::string result;
        for (unsigned i = 0; i < limit; ++i) {
            if (address > std::numeric_limits<std::uint32_t>::max() - i) return {};
            const auto offset = Rva(address + i, 1); if (!offset) return {};
            const char c = static_cast<char>(std::to_integer<unsigned char>(bytes_[*offset]));
            if (!c) return result;
            if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) >= 127) return {};
            result.push_back(c);
        }
        return {};
    }
    bool ExecutableRva(std::uint32_t address) const {
        if (!Rva(address, 1)) return false;
        for (unsigned i = 0; i < sections_; ++i) {
            const auto section = sectionTable_ + static_cast<std::size_t>(i) * 40;
            const auto start = U32(section + 12), rawBytes = U32(section + 16);
            if (address >= start && static_cast<std::uint64_t>(address) - start < rawBytes
                && (U32(section + 36) & 0x20000000u)) return true;
        }
        return false;
    }
    bool EntryExport(std::string_view entryName) const {
        if (U32(optional_ + 92) < 1) return false;
        const auto address = U32(optional_ + 96), size = U32(optional_ + 100);
        if (size < 40) return false;
        const auto directory = Rva(address, 40); if (!directory) return false;
        const auto functions = U32(*directory + 20), names = U32(*directory + 24);
        if (!functions || functions > 65536 || !names || names > 4096) return false;
        const auto functionTable = Rva(U32(*directory + 28), static_cast<std::size_t>(functions) * 4);
        const auto nameTable = Rva(U32(*directory + 32), static_cast<std::size_t>(names) * 4);
        const auto ordinals = Rva(U32(*directory + 36), static_cast<std::size_t>(names) * 2);
        if (!functionTable || !nameTable || !ordinals) return false;
        for (std::size_t i = 0; i < names; ++i) {
            const auto name = Name(U32(*nameTable + i * 4)); if (!name) return false;
            if (*name != entryName) continue;
            const auto ordinal = U16(*ordinals + i * 2); if (ordinal >= functions) return false;
            const auto entry = U32(*functionTable + static_cast<std::size_t>(ordinal) * 4);
            // 不接受转发到另一未知 DLL 的 Initialize。
            return entry && !(entry >= address && static_cast<std::uint64_t>(entry) - address < size) && ExecutableRva(entry);
        }
        return false;
    }
    std::optional<std::vector<std::string>> Imports() const {
        std::vector<std::string> imports;
        if (U32(optional_ + 92) < 2) return imports;
        if (optionalBytes_ < 112) return {};
        const auto address = U32(optional_ + 104), size = U32(optional_ + 108);
        if (!address && !size) return imports;
        if (!address || size < 20 || size > 1024 * 1024) return {};
        for (std::uint32_t i = 0; i < size / 20 && i < 4096; ++i) {
            if (static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(i) * 20 > std::numeric_limits<std::uint32_t>::max()) return {};
            const auto offset = Rva(address + i * 20, 20); if (!offset) return {};
            if (!U32(*offset) && !U32(*offset + 4) && !U32(*offset + 8) && !U32(*offset + 12) && !U32(*offset + 16)) return imports;
            auto name = Name(U32(*offset + 12)); if (!name || name->empty()) return {};
            for (auto& c : *name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            imports.push_back(std::move(*name));
        }
        return {};
    }
    // 按名字的导出（已排序）。没有导出表或没有名字时为空；表损坏或超过预算时为 nullopt。
    std::optional<std::vector<std::string>> ExportNames() const {
        std::vector<std::string> names;
        if (U32(optional_ + 92) < 1) return names;
        const auto address = U32(optional_ + 96), size = U32(optional_ + 100);
        if (!address && !size) return names;
        if (!address || size < 40) return {};
        const auto directory = Rva(address, 40); if (!directory) return {};
        const auto count = U32(*directory + 24);
        if (!count) return names;
        if (count > kExportNameLimit) return {};
        const auto table = Rva(U32(*directory + 32), static_cast<std::size_t>(count) * 4); if (!table) return {};
        names.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto name = Name(U32(*table + i * 4), kSymbolBytes); if (!name) return {};
            names.push_back(std::move(*name));
        }
        std::sort(names.begin(), names.end());
        return names;
    }
    // 每个导入 DLL（小写）按名字导入的函数；按序号导入的不列。表损坏或超过预算时为 nullopt。
    std::optional<std::vector<std::pair<std::string, std::vector<std::string>>>> NamedImports() const {
        std::vector<std::pair<std::string, std::vector<std::string>>> result;
        if (U32(optional_ + 92) < 2) return result;
        if (optionalBytes_ < 112) return {};
        const auto address = U32(optional_ + 104), size = U32(optional_ + 108);
        if (!address && !size) return result;
        if (!address || size < 20 || size > 1024 * 1024) return {};
        constexpr auto kMax = std::numeric_limits<std::uint32_t>::max();
        std::size_t total = 0;
        for (std::uint32_t i = 0; i < size / 20 && i < 4096; ++i) {
            if (static_cast<std::uint64_t>(address) + static_cast<std::uint64_t>(i) * 20 > kMax) return {};
            const auto offset = Rva(address + i * 20, 20); if (!offset) return {};
            if (!U32(*offset) && !U32(*offset + 4) && !U32(*offset + 8) && !U32(*offset + 12) && !U32(*offset + 16)) return result;
            auto dll = Name(U32(*offset + 12)); if (!dll || dll->empty()) return {};
            for (auto& c : *dll) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            // 名字表优先；旧链接器只留 IAT 时用 IAT（未绑定时内容相同）。
            const auto thunks = U32(*offset) ? U32(*offset) : U32(*offset + 16);
            std::vector<std::string> functions;
            for (std::uint32_t j = 0; thunks; ++j) {
                if (++total > kImportSymbolLimit) return {};
                if (static_cast<std::uint64_t>(thunks) + static_cast<std::uint64_t>(j) * 4 > kMax) return {};
                const auto entry = Rva(thunks + j * 4, 4); if (!entry) return {};
                const auto value = U32(*entry);
                if (!value) break;
                if (value & 0x80000000u) continue;
                if (value > kMax - 2) return {};
                auto function = Name(value + 2, kSymbolBytes); if (!function) return {};
                functions.push_back(std::move(*function));
            }
            result.emplace_back(std::move(*dll), std::move(functions));
        }
        return {};
    }
    bool CompatibleLuaImports() const {
        const auto imports = Imports();
        return imports && std::none_of(imports->begin(), imports->end(), [](const auto& name) {
            return name.starts_with("lua") && name.ends_with(".dll") && name.size() > 3
                && name[3] >= '0' && name[3] <= '9' && name != "lua53.dll";
        });
    }
    bool HasNoDelayedImports() const {
        constexpr unsigned index = 13;
        return U32(optional_ + 92) <= index || (optionalBytes_ >= 96 + (index + 1) * 8
            && !U32(optional_ + 96 + index * 8) && !U32(optional_ + 100 + index * 8));
    }
private:
    std::span<const std::byte> bytes_;
    std::size_t optional_ = 0, optionalBytes_ = 0, sectionTable_ = 0;
    std::uint32_t headers_ = 0;
    unsigned sections_ = 0;
};

Status CheckRuntimePe(const std::filesystem::path& path, bool dll, bool initialize) {
    const auto name = IO::PathUtf8(path.filename());
    if (!OrdinaryAbsoluteFile(path))
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_MISSING", name + " 缺失、不是普通绝对文件或经重解析目录；检查路径：" + IO::PathUtf8(path));
    const auto bytes = IO::ReadFileBytes(path, kPeBudget);
    if (!bytes.Succeeded()) return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_PE", "独立运行时文件无法有界读取。");
    PeBytes image(*bytes.value);
    if (!image.Header(dll))
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_PE", "独立运行时当前支持经典 x86 PE / Lua 5.3 档案；文件架构或 PE 结构不匹配。");
    if (!image.CompatibleLuaImports())
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_PROFILE", "独立扩展运行时当前采用 x86 Lua 5.3 档案；插件依赖了其他 Lua ABI 或导入表损坏。");
    if (initialize && !image.EntryExport("Initialize"))
        return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_EXPORT", "JASS / Lua 插件未提供有效的 Initialize 导出，不能声称已具备加载链。");
    return Status::Ok();
}

// 老 YDWE 的六件套，按装入的先后。
struct SixModule {
    std::string label; // 相对运行库目录，给人看的
    std::filesystem::path path;
    bool initialize = false; // 装入以后还要调用它的 Initialize
};
std::vector<SixModule> SixModules(const std::filesystem::path& root, Services::MapTestRuntimeLayout layout) {
    std::vector<SixModule> modules;
    for (const std::string name : {"ydbase.dll", "lua53.dll", "ydwar3.dll", "yd_loader.dll", "yd_jass_api.dll", "yd_lua_engine.dll"}) {
        const std::string folder = layout != Services::MapTestRuntimeLayout::YdweTree ? "" : modules.size() < 3 ? "bin" : "plugin/warcraft3";
        modules.push_back({folder.empty() ? name : folder + "/" + name, folder.empty() ? root / name : root / folder / name, modules.size() >= 4});
    }
    return modules;
}
// 六件套是否齐全；KKWE 没有 lua53.dll / ydwar3.dll，要按插件目录装入。
bool SixModuleRuntime(const std::filesystem::path& root, Services::MapTestRuntimeLayout layout) {
    return std::ranges::all_of(SixModules(root, layout), [](const SixModule& module) {
        std::error_code error;
        return std::filesystem::is_regular_file(module.path, error) && !error;
    });
}

// 挑定的这些里会参加计算的。选了什么见 selected，它已经是最后的结果。
Result<Services::MapTestExtras> ExtrasOf(const Services::MapTestArtifact& selected, const std::string& bootstrapSha256) {
    using Engine = Services::MapTestExtras::Engine;
    Services::MapTestExtras extras;
    const auto add = [&](const std::filesystem::path& file, const std::string& sha256) {
        extras.files.push_back({LowerAscii(IO::PathUtf8(file.filename())), std::stoull(sha256.substr(0, 16), nullptr, 16)});
    };
    std::vector<std::filesystem::path> modules;
    if (selected.useOwnedLuaRuntime) {
        extras.engine = Engine::Own;
        add(Services::kMapTestOwnLuaFile, bootstrapSha256);
    } else if (!selected.runtimeModules.empty()) {
        extras.engine = Engine::Kkwe;
        for (const auto& module : selected.runtimeModules) modules.push_back(selected.runtimeRoot / module.relativePath);
    } else if (!selected.runtimeRoot.empty()) {
        extras.engine = Engine::Ydwe;
        for (auto& module : SixModules(selected.runtimeRoot, selected.runtimeLayout)) modules.push_back(std::move(module.path));
    }
    for (const auto& file : modules) {
        const auto sha = Sha256File(file);
        if (!sha.Succeeded()) return {std::nullopt, sha.diagnostics};
        add(file, *sha.value);
    }
    for (const auto* files : {&selected.externalDependencyFiles, &selected.legacyPluginFiles})
        for (const auto& file : *files) add(file.path, file.sha256);
    std::ranges::sort(extras.files, {}, &Services::MapTestExtras::File::name);
    return Result<Services::MapTestExtras>::Success(std::move(extras));
}

std::string JoinNames(const std::vector<std::string>& names) {
    std::string list;
    for (const auto& name : names) {
        if (list.size() >= 4096) { list += "等"; break; }
        if (!list.empty()) list += "、";
        list += name;
    }
    return list;
}
} // namespace

Result<std::vector<std::string>> InspectExternalDependencyPe(std::span<const std::byte> bytes, std::string_view entry) {
    PeBytes image(bytes);
    if (!image.Header(true) || !image.HasNoDelayedImports())
        return Failure<std::vector<std::string>>("EXTERNAL_DEPENDENCY_PE",
            "需要有效的 x86 PE DLL，当前声明格式不接受延迟导入。");
    if (!entry.empty() && !image.EntryExport(entry))
        return Failure<std::vector<std::string>>("EXTERNAL_DEPENDENCY_ENTRY",
            "缺少可执行的本模块入口导出 " + std::string(entry) + "。");
    auto imports = image.Imports();
    if (!imports)
        return Failure<std::vector<std::string>>("EXTERNAL_DEPENDENCY_IMPORTS", "DLL 导入表损坏或超过预算。");
    return Result<std::vector<std::string>>::Success(std::move(*imports));
}

Result<RuntimeModuleImage> InspectRuntimeModulePe(std::span<const std::byte> bytes) {
    PeBytes image(bytes);
    if (!image.Header(true))
        return Failure<RuntimeModuleImage>("MAP_TEST_RUNTIME_PE", "不是有效的 x86 PE DLL。");
    auto imports = image.Imports();
    if (!imports) return Failure<RuntimeModuleImage>("MAP_TEST_RUNTIME_PE", "DLL 导入表损坏或超过预算。");
    RuntimeModuleImage result;
    result.imports = std::move(*imports);
    result.initialize = image.EntryExport("Initialize");
    if (auto named = image.NamedImports()) { result.namedImports = std::move(*named); result.namedImportsKnown = true; }
    if (auto exports = image.ExportNames()) { result.exports = std::move(*exports); result.exportsKnown = true; }
    return Result<RuntimeModuleImage>::Success(std::move(result));
}

Status CheckRuntimeModuleVersions(const std::vector<PlannedRuntimeModule>& modules, const std::filesystem::path& root) {
    const auto lower = [](std::string text) {
        for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return text;
    };
    const auto fileName = [](const std::string& label) {
        const auto slash = label.find_last_of("/\\");
        return slash == std::string::npos ? label : label.substr(slash + 1);
    };
    // 同名文件只认计划里第一个：游戏里后面的导入按名字绑到已装入的那个。
    std::map<std::string, const PlannedRuntimeModule*> providers;
    for (const auto& module : modules) providers.emplace(lower(fileName(module.label)), &module);
    for (const auto& module : modules) {
        if (!module.image.namedImportsKnown) continue;
        for (const auto& [dll, functions] : module.image.namedImports) {
            const auto provider = providers.find(dll);
            if (provider == providers.end() || provider->second == &module || !provider->second->image.exportsKnown) continue;
            const auto& exports = provider->second->image.exports;
            std::size_t missing = 0;
            const std::string* example = nullptr;
            for (const auto& function : functions) {
                if (std::binary_search(exports.begin(), exports.end(), function)) continue;
                ++missing;
                if (!example) example = &function;
            }
            if (!missing) continue;
            const auto& source = provider->second->label;
            return Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_MISMATCH",
                "运行库目录 " + IO::PathUtf8(root) + " 里的文件不是同一版本：" + module.label + " 要用 " + source + " 里的 "
                + std::to_string(missing) + " 个函数，这个 " + fileName(source) + " 里没有（如 " + example->substr(0, 120)
                + "）。游戏装入时会失败（Win32 127）。请把这个目录换回同一版本的完整 YDWE / KKWE，或在设置里改选别的目录。");
        }
    }
    return Status::Ok();
}

Result<Services::MapTestLaunchPlan> BuildIndependentMapTestLaunchPlan(const Services::MapTestArtifact& artifact,
    const Services::MapTestProgress& progress) {
    if (artifact.enableLuaHotReload && !artifact.useOwnedLuaRuntime)
        return Failure<LaunchPlan>("MAP_TEST_LUA_RELOAD_RUNTIME", "Lua 热重载不能附加到普通 JASS 或外部扩展运行时。");
    try {
        if (progress) progress("verify");
        auto requirements = InspectMapRuntime(artifact, progress);
        if (!requirements.Succeeded()) return {std::nullopt, std::move(requirements.diagnostics)};
        if (progress) progress("check-runtime");
        const bool required = !requirements.value->missing.empty();
        if (artifact.useOwnedLuaRuntime && required)
            return Failure<LaunchPlan>("MAP_TEST_OWN_LUA_EXTENSION_UNSUPPORTED",
                "经典 Lua 生成入口只绑定原版接口，无法绑定外部声明 "
                + requirements.value->missing.begin()->substr(0, 80) + "。");
        auto selected = artifact;
        selected.externalDependencyFiles.clear();
        // 设置里的 YDWE 目录可能就是游戏目录（不用 YDWE 时函数表取自游戏）：那里没有扩展运行库。
        if (Trigger::UiCatalog::IsGameRoot(selected.runtimeYdweRoot)) selected.runtimeYdweRoot.clear();
        // 几个窗口打一局时不热重载：只改到其中一个，这一局就不同步了。
        if (selected.openMatch) selected.handwrittenLuaHotReload = false;
        std::vector<Diagnostic> notes;
        auto needed = requirements.value->signatures;
        for (const auto& name : requirements.value->missing) needed.try_emplace(name, "");
        const auto& entries = requirements.value->luaEntries;
        const bool wantsYdweLua = !selected.useOwnedLuaRuntime && !entries.empty()
            && (selected.handwrittenLuaEngine == Services::MapTestLuaEngine::Ydwe || !requirements.value->nonUtf8Lua.empty());
        const auto& optional = requirements.value->luaNatives;
        std::vector<Diagnostic> providerIssues;
        bool directoryUnavailable = false;
        std::optional<std::pair<std::filesystem::path, Services::MapTestRuntimeLayout>> legacyLayout;
        // 认领 Dz 接口后剩下的扩展接口；后续选择与报错都只看这一部分。
        bool remainingRequired = required;
        if ((required || wantsYdweLua) && !selected.externalDependenciesDirectory.empty()) {
            const auto inventory = Services::QueryExternalDependencies(selected.externalDependenciesDirectory);
            if (!inventory.Succeeded()) {
                directoryUnavailable = true;
                if (!inventory.diagnostics.empty())
                    notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_DIRECTORY_UNAVAILABLE",
                        inventory.diagnostics.front().message});
            } else {
                // KKWE Dz：插件里能找到原名的接口由 dz_w3_plugin.dll 提供；逐接口注册未核验。
                for (const auto& provider : inventory.value->providers) {
                    if (!required || provider.kind != Services::ExternalDependencyKind::KkweDz || !provider.usable) continue;
                    const auto& plugin = provider.files.front();
                    std::size_t claimed = 0;
                    for (auto item = needed.begin(); item != needed.end();) {
                        if (!std::binary_search(plugin.candidateNatives.begin(), plugin.candidateNatives.end(), item->first)) { ++item; continue; }
                        item = needed.erase(item);
                        ++claimed;
                    }
                    if (!claimed) continue;
                    selected.legacyPluginFiles.push_back(plugin);
                    // 外部依赖会随原平台更新：每次测试都用目录里现有的版本，不按固定 SHA 拒绝；
                    // SHA 只记在测试回执里，供本次装入前后核对是同一个文件。
                    notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_DZ_SELECTED",
                        "本次装入 KKWE Dz 插件 " + IO::PathUtf8(plugin.path) + "，提供本图用到的 "
                        + std::to_string(claimed) + " 个 Dz 接口。"});
                    break;
                }
                remainingRequired = !needed.empty();
                // 仅必需接口可以选中提供者；主动选用 YDWE 的 Lua 也不与声明式提供者混装。
                if (remainingRequired && !wantsYdweLua) {
                    auto files = Services::SelectExternalDependencyFiles(*inventory.value, needed);
                    if (files.Succeeded()) selected.externalDependencyFiles = std::move(*files.value);
                    else providerIssues = std::move(files.diagnostics);
                }
                if (selected.externalDependencyFiles.empty() && selected.runtimeRoot.empty()) {
                    const Services::ExternalDependencyProvider* legacy = nullptr;
                    for (const auto& provider : inventory.value->providers) {
                        if (!provider.usable || provider.kind != Services::ExternalDependencyKind::Ydwe) continue;
                        const auto contains = [&](const auto& entry) {
                            return std::any_of(provider.files.begin(), provider.files.end(), [&](const auto& file) {
                                return std::find(file.candidateNatives.begin(), file.candidateNatives.end(), entry.first)
                                    != file.candidateNatives.end();
                            });
                        };
                        if (remainingRequired && !std::all_of(needed.begin(), needed.end(), contains)) continue;
                        if (legacy) {
                            notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_YDWE_CONFLICT",
                                "有多套 YDWE 扩展匹配本图；请在地图测试设置中明确选择运行时目录。"});
                            legacy = nullptr;
                            break;
                        }
                        legacy = &provider;
                    }
                    if (legacy) {
                        legacyLayout.emplace(legacy->root, legacy->ydweTree
                            ? Services::MapTestRuntimeLayout::YdweTree : Services::MapTestRuntimeLayout::Flat);
                        for (const auto& file : legacy->files)
                            notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_YDWE_SELECTED",
                                "本次使用识别出的 YDWE 目录，文件 " + IO::PathUtf8(file.path) + "。"});
                    }
                }
            }
        }
        for (const auto& name : requirements.value->embeddedDlls)
            notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_MAP_DLL",
                "地图里的 " + name + " 不会作为外部依赖 DLL 加载。"});
        const bool covered = !selected.externalDependencyFiles.empty();
        if (covered) {
            selected.runtimeRoot.clear();
            selected.runtimeYdweRoot.clear();
            for (const auto& file : selected.externalDependencyFiles)
                notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "EXTERNAL_DEPENDENCY_SELECTED",
                    "本次选择提供者 " + file.providerId + "，文件 " + IO::PathUtf8(file.path) + "。"});
        }
        // 作者手写 Lua 必须有 Lua 运行环境才会执行；普通游戏会把 exec-lua 当作无效作弊码忽略。
        for (const auto& module : requirements.value->missingLua)
            notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_LUA_ENTRY_MISSING",
                "脚本用 exec-lua 加载模块 “" + module + "”，但地图里没有 " + Audastra::Runtime32::LuaModuleMember(module)
                + "，这个模块不会运行。需要它的话，请在 Lua 脚本页导入该文件。"});
        bool handwrittenYdwe = false;
        if (!requirements.value->luaModules.empty()) {
            std::string list;
            for (const auto& module : requirements.value->luaModules) { if (!list.empty()) list += "、"; list += module; }
            notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "MAP_TEST_LUA_REQUIRE_MODULES", "Lua 词法依赖：" + list + "；动态 require 不作为完整性证明。"});
        }
        if (!selected.useOwnedLuaRuntime && !entries.empty()) {
            std::string modules;
            for (std::size_t i = 0; i < entries.size() && i < 3; ++i) modules += (i ? "、" : "") + entries[i];
            if (entries.size() > 3) modules += " 等";
            const auto& nonUtf8 = requirements.value->nonUtf8Lua;
            if (selected.handwrittenLuaEngine == Services::MapTestLuaEngine::Owned && (!remainingRequired || covered) && nonUtf8.empty()) {
                selected.useOwnedLuaRuntime = true;
                selected.enableLuaHotReload = selected.handwrittenLuaHotReload;
                notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "MAP_TEST_LUA_OWNED",
                    "地图用 exec-lua 加载 Lua 模块 " + modules + "，使用 Audastra 自带 Lua 环境"
                    + (selected.enableLuaHotReload ? "；修改 Lua 文件并应用后，可用“热重载”送进游戏。" : "。"), std::nullopt});
            } else {
                handwrittenYdwe = true;
                if (selected.handwrittenLuaEngine == Services::MapTestLuaEngine::Ydwe)
                    notes.push_back({DiagnosticSeverity::Info,"Map.Test.Runtime","MAP_TEST_LUA_YDWE",
                        "作者选择 YDWE 的 Lua 环境加载模块 " + modules + "；本次不使用自带环境，不能热重载。",{}});
                if (selected.handwrittenLuaEngine == Services::MapTestLuaEngine::Owned)
                    notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_LUA_YDWE_FALLBACK",
                        (remainingRequired ? std::string("地图还用到原版游戏没有的接口")
                            : "Lua 文件 " + nonUtf8.front() + " 不是 UTF-8 编码")
                        + "，自带 Lua 环境不支持，本次改用 YDWE 的 Lua 引擎（不能热重载）。", std::nullopt});
            }
        }
        if (selected.useOwnedLuaRuntime) {
            if (requirements.value->luaNativeBudgetExceeded)
                notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_LUA_OPTIONAL_SCAN_INCOMPLETE",
                    "可选 jass.japi 取值扫描未完成（解析失败或超过预算）；仍会启动，未提供的接口返回 nil。"});
            std::string unavailable;
            for (const auto& [name, signature] : optional) {
                if (std::any_of(selected.externalDependencyFiles.begin(), selected.externalDependencyFiles.end(),
                    [&](const auto& file) {
                        return file.natives.contains(name);
                    })) continue;
                if (!unavailable.empty()) unavailable += "、";
                unavailable += name;
            }
            if (!unavailable.empty() || (requirements.value->luaModules.contains("jass.japi") && !covered))
                notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_LUA_OPTIONAL_EXTENSIONS",
                    unavailable.empty() ? "本次没有选中 jass.japi 提供者；动态接口查找可能为空。"
                    : "这些可选 jass.japi 接口没有匹配的提供者，查询将返回 nil：" + unavailable + "。"});
            selected.runtimeRoot.clear(); selected.runtimeYdweRoot.clear();
        }
        const bool extension = (remainingRequired && !covered) || handwrittenYdwe;
        if (selected.onlyNeededRuntime && !extension && !requirements.value->unclearLua) { selected.runtimeRoot.clear(); selected.runtimeYdweRoot.clear(); }
        if (extension && selected.runtimeRoot.empty()) {
            if (legacyLayout) {
                selected.runtimeRoot = legacyLayout->first;
                selected.runtimeLayout = legacyLayout->second;
            } else if (!selected.runtimeYdweRoot.empty()) {
                selected.runtimeRoot = Services::MapTestYdweInstallRoot(selected.runtimeYdweRoot);
                selected.runtimeLayout = Services::MapTestRuntimeLayout::YdweTree;
            } else if (IsPluginConfigRuntime(selected.externalDependenciesDirectory)) {
                selected.runtimeRoot = selected.externalDependenciesDirectory;
                selected.runtimeLayout = Services::MapTestRuntimeLayout::YdweTree;
            }
        }
        // KKWE：没有老 YDWE 的六件套，按 plugin/warcraft3 里的插件（config.cfg 设为 0 的除外）及其 bin 依赖装入。
        const bool pluginConfig = !selected.useOwnedLuaRuntime && !selected.runtimeRoot.empty()
            && !SixModuleRuntime(selected.runtimeRoot, selected.runtimeLayout) && IsPluginConfigRuntime(selected.runtimeRoot);
        std::vector<std::string> unmatchedNatives;
        if (pluginConfig) {
            std::vector<std::string> natives;
            if (remainingRequired && !covered)
                for (const auto& [name, signature] : needed) natives.push_back(name);
            auto modules = PlanPluginConfigRuntime(selected.runtimeRoot, natives);
            if (!modules.Succeeded()) {
                auto diagnostics = std::move(modules.diagnostics);
                diagnostics.insert(diagnostics.end(), notes.begin(), notes.end());
                return {std::nullopt, std::move(diagnostics)};
            }
            selected.runtimeLayout = Services::MapTestRuntimeLayout::PluginConfig;
            selected.runtimeModules = std::move(modules.value->modules);
            notes.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "MAP_TEST_PLUGIN_RUNTIME_SELECTED",
                "本次按 KKWE 运行库 " + IO::PathUtf8(selected.runtimeRoot) + " 装入插件："
                + JoinNames(modules.value->plugins) + "。"});
            if (!modules.value->missing.empty())
                notes.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_PLUGIN_RUNTIME_MISSING_PLUGIN",
                    "config.cfg 启用了、plugin/warcraft3 里却没有的插件，本次不装：" + JoinNames(modules.value->missing) + "。"});
            unmatchedNatives = std::move(modules.value->unmatchedNatives);
        }
        if (extension && selected.runtimeRoot.empty()) {
            const auto code = handwrittenYdwe ? "MAP_TEST_LUA_RUNTIME_REQUIRED"
                : "MAP_TEST_RUNTIME_REQUIRED";
            std::string message;
            auto primaryCode = std::string(code);
            if (remainingRequired) {
                if (providerIssues.empty()) {
                    std::vector<std::string> names;
                    for (const auto& [name, signature] : needed) names.push_back(name);
                    providerIssues = Services::MissingNatives(names);
                    providerIssues.front().code = directoryUnavailable ? "EXTERNAL_DEPENDENCY_DIRECTORY" : code;
                }
                primaryCode = providerIssues.front().code;
                message = std::move(providerIssues.front().message);
                notes.insert(notes.begin(), providerIssues.begin() + 1, providerIssues.end());
                if (!wantsYdweLua) message += " 请将带 provider.json 的兼容提供者放入外部依赖目录，或";
                else message += " 请";
            } else {
                message = "此地图用 exec-lua 加载 Lua，需要 YDWE 的 Lua 引擎。请";
            }
            message += "在设置中配置本机 YDWE / KKWE 目录或包含六个 DLL 的独立运行时目录，无需启动 YDWE。";
            if (handwrittenYdwe && !remainingRequired)
                message += " 也可在地图测试设置中改用 Audastra 自带 Lua 环境。";
            auto rejected = Failure<LaunchPlan>(std::move(primaryCode), std::move(message));
            rejected.diagnostics.insert(rejected.diagnostics.end(), notes.begin(), notes.end());
            return rejected;
        }
        // 先按脚本所需接口选择目录，再只生成一次计划，避免额外整图读取。
        auto plan = Services::BuildMapTestLaunchPlan(selected);
        if (!plan.Succeeded()) return plan;
        plan.value->luaEntryModules = entries;
        plan.diagnostics.insert(plan.diagnostics.end(), notes.begin(), notes.end());
        if (pluginConfig && !unmatchedNatives.empty())
            plan.diagnostics.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime", "MAP_TEST_PLUGIN_RUNTIME_NATIVE_UNMATCHED",
                "这些接口在 KKWE 运行库的文件里没找到名字，进图后可能不可用：" + JoinNames(unmatchedNatives) + "。"});
        if (!selected.runtimeRoot.empty() && !pluginConfig) {
            if (remainingRequired) plan.diagnostics.push_back({DiagnosticSeverity::Warning, "Map.Test.Runtime",
                "MAP_TEST_LEGACY_NATIVE_UNVERIFIED", "旧 YDWE 路径按六 DLL 兼容布局启动，无法逐接口核验其实际注册。"});
            const auto rejected = [&](const Status& status) -> Result<LaunchPlan> {
                auto diagnostics = status.diagnostics;
                diagnostics.insert(diagnostics.end(), notes.begin(), notes.end());
                return {std::nullopt, std::move(diagnostics)};
            };
            const auto modules = SixModules(selected.runtimeRoot, selected.runtimeLayout);
            // 先把六个文件都查一遍：缺几个一次列全，不让作者补一个、再测一次、再发现下一个。
            std::vector<std::string> absent;
            for (const auto& module : modules) if (!OrdinaryAbsoluteFile(module.path)) absent.push_back(IO::PathUtf8(module.path));
            if (!absent.empty()) return rejected(Status::Failure("Map.Test.Runtime", "MAP_TEST_RUNTIME_MISSING",
                "YDWE / 运行时目录缺少 " + std::to_string(absent.size()) + " 个文件（或不是普通文件、经重解析目录）："
                    + JoinNames(absent)));
            std::vector<PlannedRuntimeModule> planned;
            for (const auto& [label, path, initialize] : modules) {
                const auto status = CheckRuntimePe(path, true, initialize);
                if (!status.Succeeded()) return rejected(status);
                const auto bytes = IO::ReadFileBytes(path, kPeBudget);
                if (!bytes.Succeeded()) continue;
                auto image = InspectRuntimeModulePe(*bytes.value);
                if (image.Succeeded()) planned.push_back({label, std::move(*image.value)});
            }
            // 六个文件来自不同版本时（例如 KKWE 插件配老 YDWE 的 bin），游戏装入插件会以 Win32 127 失败；启动前拦下。
            const auto versions = CheckRuntimeModuleVersions(planned, selected.runtimeRoot);
            if (!versions.Succeeded()) return rejected(versions);
        }
        if (selected.useOwnedLuaRuntime || !selected.runtimeRoot.empty() || covered || !selected.legacyPluginFiles.empty()) {
            for (const auto& [file, dll] : {std::pair{selected.runtimeBridge, false}, std::pair{selected.runtimeBootstrap, true},
                    std::pair{selected.gameRoot / "war3.exe", false}, std::pair{selected.gameRoot / "Game.dll", true}}) {
                const auto status = CheckRuntimePe(file, dll, false);
                if (!status.Succeeded()) return {std::nullopt, status.diagnostics};
            }
            plan.diagnostics.push_back({DiagnosticSeverity::Info, "Map.Test.Runtime", "MAP_TEST_RUNTIME_PROFILE",
                selected.useOwnedLuaRuntime
                    ? "自有经典 Lua 运行时来源与语法预检通过；实际 Game.dll 身份与 Lua 初始化由独立启动器及 bootstrap 回执确认。"
                    : pluginConfig
                    ? "KKWE 运行库预检通过；实际 Game.dll 身份与插件初始化由独立启动器及 bootstrap 回执确认。"
                    : "独立 x86 Lua 5.3 扩展运行时预检通过；实际 Game.dll 身份与插件初始化由独立启动器及 bootstrap 回执确认。", std::nullopt});
        }
        auto extras = ExtrasOf(selected, plan.value->runtimeBootstrapSha256);
        if (!extras.Succeeded()) return {std::nullopt, std::move(extras.diagnostics)};
        plan.value->extras = std::move(*extras.value);
        return plan;
    } catch (const std::bad_alloc&) {
        return Failure<LaunchPlan>("MAP_TEST_RUNTIME_BUDGET", "测试运行时检查无法取得预算内存，未启动游戏。");
    } catch (const std::exception&) {
        return Failure<LaunchPlan>("MAP_TEST_RUNTIME_PREFLIGHT", "测试运行时只读检查失败，未启动游戏或修改安装配置。");
    }
}
} // namespace War3Map::Script
