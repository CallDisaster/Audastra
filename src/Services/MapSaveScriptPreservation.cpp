#include "MapSaveScriptPreservation.h"

#include "War3MapCore/Jass/JassDeclarationIndex.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <Windows.h>

#include <algorithm>
#include <map>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace War3Map::Services::ScriptPreservation {
namespace {

bool SameName(std::string_view left, std::string_view right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
        const auto lower = [](char value) { return value >= 'A' && value <= 'Z' ? char(value + 'a' - 'A') : value; };
        return lower(a) == lower(b);
    });
}

// 源归档里的成员原字节；读取失败时返回空，调用方按“不能证明”处理。
struct SourceMember { bool present = false; std::vector<std::byte> bytes; };

std::optional<SourceMember> ReadSource(const MapArchiveSession& archive, std::string_view name) {
    const std::vector<std::string> names{std::string(name)};
    auto captured = archive.CaptureExactMembers(names, ScriptMemberLimits());
    if (!captured.Succeeded() || !captured.value || captured.value->size() != 1) return std::nullopt;
    auto& member = captured.value->front();
    return SourceMember{member.present, std::move(member.bytes)};
}

// 本次保存的最终成员与源归档相同（同样存在且字节相同，或同样不存在）。
bool Unchanged(const MapSaveTask& task, std::string_view name) {
    const auto replaced = std::find_if(task.replacements.begin(), task.replacements.end(),
        [&](const auto& member) { return SameName(member.name, name); });
    const bool removed = std::any_of(task.removals.begin(), task.removals.end(),
        [&](const auto& member) { return SameName(member, name); });
    if (replaced == task.replacements.end() && !removed) return true;
    const auto source = ReadSource(*task.archive, name);
    if (!source) return false;
    if (replaced == task.replacements.end()) return !source->present;
    return source->present && source->bytes == replaced->data;
}

std::optional<std::vector<ObjectData::ObjectRecord>> SourceRecords(const MapSaveTask& task,
    ObjectData::ObjectType type, const std::vector<ObjectData::ObjectRecord>& current) {
    const auto name = ObjectData::NativeFileName(type);
    // 成员未变时两边用同一份记录，比较结果只反映真实改动。
    if (Unchanged(task, name)) return current;
    const auto source = ReadSource(*task.archive, name);
    if (!source) return std::nullopt;
    if (!source->present) return std::vector<ObjectData::ObjectRecord>{};
    auto parsed = ObjectData::NativeObjectCodec(type).Parse(source->bytes);
    const auto* native = parsed.Succeeded() && parsed.document
        ? dynamic_cast<const ObjectData::NativeObjectDocument*>(parsed.document.get()) : nullptr;
    if (!native) return std::nullopt;
    return std::vector<ObjectData::ObjectRecord>(native->Objects().begin(), native->Objects().end());
}

std::string Signature(const Jass::DeclarationSymbol& symbol) {
    std::string text = "takes ";
    if (symbol.parameters.empty()) text += "nothing";
    for (std::size_t index = 0; index < symbol.parameters.size(); ++index) {
        if (index) text += ", ";
        text += symbol.parameters[index].type;
    }
    return text + " returns " + (symbol.type.empty() ? std::string("nothing") : symbol.type);
}

std::optional<std::map<std::string, std::string>> Functions(std::span<const std::byte> bytes) {
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const Jass::JassSource sources[]{{"war3map.j", text}};
    const auto index = Jass::IndexJassDeclarations(sources);
    if (!index.completed) return std::nullopt;
    std::map<std::string, std::string> functions;
    for (const auto& symbol : index.symbols)
        if (symbol.kind == Jass::DeclarationKind::Function) functions.emplace(symbol.name, Signature(symbol));
    return functions;
}

// 不看本次构建结果就能确定的条件。
bool MayPreserve(const MapSaveTask& task, const Script::MapScriptBuildRequest& request) {
    if (!task.preserveUnaffectedScript || !task.archive || request.luaTarget) return false;
    // 启动和客户端身份属于构建语义；仅有历史按需批准、实际无依赖时仍可保留作者脚本。
    if (!request.toolchain.mapRuntimeBoot) return true;
    const auto& boot = *request.toolchain.mapRuntimeBoot;
    return !boot.ownsExisting && !(boot.enabled && !boot.onlyIfUsed);
}

// 触发器或脚本成员有改动、源物编读不出时返回空。
std::optional<Script::MapScriptBuildRequest> SourceRequest(const MapSaveTask& task,
    const Script::MapScriptBuildRequest& request, std::string_view scriptMember) {
    for (const std::string_view name : {std::string_view("war3map.wtg"), std::string_view("war3map.wct"), scriptMember})
        if (!Unchanged(task, name)) return std::nullopt;
    auto source = request;
    source.omitWarVKObjects = false;
    source.finalSaveMembers.reset();
    source.editedMapMembers.clear();
    source.removedMapMembers.clear();
    source.compile = false;
    source.toolchain.onStage = nullptr;
    auto units = SourceRecords(task, ObjectData::ObjectType::Unit, request.units);
    auto items = SourceRecords(task, ObjectData::ObjectType::Item, request.items);
    auto abilityRecords = SourceRecords(task, ObjectData::ObjectType::Ability, request.abilities);
    if (!units || !items || !abilityRecords) return std::nullopt;
    source.units = std::move(*units);
    source.items = std::move(*items);
    source.abilities = std::move(*abilityRecords);
    return source;
}

std::filesystem::path SourceWorkDirectory(const Script::MapScriptBuildRequest& request) {
    return request.toolchain.workDir / "source-check";
}

// 第二份构建多占约一个核和几百 MB 内存；核少或内存紧时仍先后进行。
bool RoomForSecondBuild() {
    if (std::thread::hardware_concurrency() < 4) return false;
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    constexpr ULONGLONG kGiB = 1024ull * 1024 * 1024;
    return GlobalMemoryStatusEx(&status) && status.ullAvailPageFile >= 3 * kGiB && status.ullAvailPhys >= 2 * kGiB;
}

} // namespace

void SourceScriptBuild::Start(const MapSaveTask& task, const Script::MapScriptBuildRequest& request,
    std::string_view scriptMember) {
    const auto& toolchain = request.toolchain;
    using Script::ScriptEngine;
    // 外部工具可能共用自己目录里的文件，不同时跑两份。
    if (worker_.joinable() || !task.concurrentSourceCheck || !MayPreserve(task, request) || toolchain.workDir.empty()
        || !toolchain.layout || toolchain.preprocessor != ScriptEngine::Builtin || toolchain.vjass != ScriptEngine::Builtin
        || toolchain.checker != ScriptEngine::Builtin || toolchain.crossCheck || !RoomForSecondBuild()) return;
    cancelled_ = false;
    result_.reset();
    workDir_ = SourceWorkDirectory(request);
    try {
        worker_ = std::thread([this, &task, input = request, member = std::string(scriptMember)] {
            try {
                auto source = SourceRequest(task, input, member);
                if (!source || cancelled_) return;
                source->compile = true;
                source->toolchain.workDir = workDir_;
                source->toolchain.inProcessOnly = true;
                source->toolchain.onStage = [this](std::string_view) {
                    if (cancelled_) throw std::runtime_error("source script build cancelled");
                };
                auto built = Script::BuildMapScript(*source);
                if (!cancelled_ && built.FinalScript() && built.generated.Succeeded()) result_ = std::move(built);
            } catch (...) {} // 没有结果时由判定处当场构建并报告
        });
    } catch (const std::system_error&) {} // 起不了线程：照旧先后进行
}

std::optional<Script::MapScriptBuildResult> SourceScriptBuild::Take() {
    if (worker_.joinable()) worker_.join();
    return std::exchange(result_, std::nullopt);
}

void SourceScriptBuild::Discard() noexcept {
    if (!worker_.joinable()) return;
    cancelled_ = true;
    worker_.join();
    result_.reset();
    std::error_code ignored;
    std::filesystem::remove_all(workDir_, ignored);
}

std::optional<std::vector<std::byte>> UnaffectedSourceScript(const MapSaveTask& task,
    const Script::MapScriptBuildRequest& request, const Script::MapScriptBuildResult& built,
    std::span<const MemberReplacement> prepared, std::string_view scriptMember, SourceScriptBuild& sourceBuild) {
    if (!MayPreserve(task, request) || !built.pipeline || built.luaPipeline || built.classicLuaBundle)
        return std::nullopt;
    // 联动测试的副本这一次真去掉了 WarVK 对象：源脚本可能正建着它们，不能沿用。当前一个对象都没有时
    // 副本与正常保存相同，照常按下面的比较判断（源状态一律按正常保存生成），和不联动的测试等价。
    if (built.omittedWarVKObjects > 0) return std::nullopt;
    const auto& pipeline = *built.pipeline;
    if (request.toolchain.mapRuntimeBoot && request.toolchain.mapRuntimeBoot->enabled) {
        const auto usage = Script::AnalyzeMapRuntimeUsage(pipeline.script);
        if (!usage.Succeeded() || usage.value->required) return std::nullopt;
    }
    // 模板生成物编或导入文件时这些产物也要写入，不能只沿用脚本。
    if (!pipeline.objectMembers.empty() || !pipeline.templateImports.empty()) return std::nullopt;
    if (prepared.size() != 1 || !SameName(prepared.front().name, scriptMember)) return std::nullopt;
    const bool templates = pipeline.templateWholeChunk || pipeline.templateExpressions > 0;
    // 与本次构建同时进行的那一份只在条件和输入完全相同时启动；拿不到就在这里当场构建。
    std::optional<Script::MapScriptBuildResult> full;
    if (templates) full = sourceBuild.Take();
    else sourceBuild.Discard();
    if (!full) {
        auto source = SourceRequest(task, request, scriptMember);
        if (!source) return std::nullopt;
        // 档案已冻结时，完整构建里的生成器用相同输入；借用这一次实际生成结果作比较。
        // 未冻结档案时 compile=false 的 include 解析路径不同，仍保留原单独生成核对。
        if ((!templates || !source->toolchain.layout) && !Script::GeneratedTextMatchesSource(*source, built)) return std::nullopt;
        if (templates) {
            source->compile = true;
            source->toolchain.workDir = SourceWorkDirectory(request);
            full = Script::BuildMapScript(*source);
        }
    }
    if (full) {
        // 模板还会读物编（slk 库、技能命令串）：用源地图状态完整构建一次，最终脚本相同才算不受影响。
        const auto* script = full->FinalScript();
        if (!full->generated.Succeeded() || full->generated.text != built.generated.text
            || !full->pipeline || !script || *script != pipeline.script
            || !full->pipeline->objectMembers.empty() || !full->pipeline->templateImports.empty())
            return std::nullopt;
    }

    auto original = ReadSource(*task.archive, scriptMember);
    if (!original || !original->present) return std::nullopt;
    // 源脚本须是完整地图脚本；空文件或占位内容不能沿用。
    const auto functions = Functions(original->bytes);
    if (!functions || !functions->contains("main") || !functions->contains("config")) return std::nullopt;
    return std::move(original->bytes);
}

void ReportSignatureChanges(std::span<const std::byte> source, std::span<const std::byte> saved,
    bool preserved, std::vector<Diagnostic>& diagnostics) {
    const auto before = Functions(source);
    const auto after = Functions(saved);
    if (!before || !after) return;
    std::vector<std::string> changes;
    for (const auto& [name, signature] : *before) {
        const auto found = after->find(name);
        if (found != after->end() && found->second != signature)
            changes.push_back(name + "：" + signature + " → " + found->second);
    }
    if (changes.empty()) return;
    constexpr std::size_t kShown = 10;
    std::string list;
    for (std::size_t index = 0; index < changes.size() && index < kShown; ++index)
        list += (index ? "；" : "") + changes[index];
    if (changes.size() > kShown) list += "；等 " + std::to_string(changes.size()) + " 个";
    const auto count = std::to_string(changes.size());
    diagnostics.push_back(preserved
        ? Diagnostic{DiagnosticSeverity::Info, "构建", "SCRIPT_FUNCTION_SIGNATURE_DIFFERS",
            "本机函数库生成的脚本有 " + count + " 个函数签名与地图原脚本不同，本次沿用原脚本：" + list}
        : Diagnostic{DiagnosticSeverity::Warning, "构建", "SCRIPT_FUNCTION_SIGNATURE_CHANGED",
            "重建后的脚本有 " + count + " 个函数签名与地图原脚本不同，多半是本机函数库版本与作者保存时不同：" + list});
}

} // namespace War3Map::Services::ScriptPreservation
