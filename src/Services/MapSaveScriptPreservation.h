#pragma once

#include "War3MapCore/Services/MapSaveService.h"
#include "War3MapCore/Script/MapScriptBuild.h"

#include <atomic>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace War3Map::Services::ScriptPreservation {

// 判定要用“源地图状态”的完整构建结果。它只取冻结的归档和归档成员，和本次构建的结果无关，
// 所以可以和本次构建同时进行，大图保存不必先后等两遍。只在进程内后端、机器有余量时启动；
// 没启动、失败或取消都返回空，由判定处当场构建，判定方式不变。
class SourceScriptBuild {
public:
    SourceScriptBuild() = default;
    ~SourceScriptBuild() { Discard(); }
    SourceScriptBuild(const SourceScriptBuild&) = delete;
    SourceScriptBuild& operator=(const SourceScriptBuild&) = delete;

    // task 的归档、待写成员和 request 指向的冻结输入在 Take 或 Discard 返回之前不能改动。
    void Start(const MapSaveTask& task, const Script::MapScriptBuildRequest& request, std::string_view scriptMember);
    // 等构建结束并取走结果；只有得到完整脚本时才有值。
    [[nodiscard]] std::optional<Script::MapScriptBuildResult> Take();
    // 不再需要：到下一个构建阶段就停，等线程结束，删掉它的中间文件。
    void Discard() noexcept;

private:
    std::thread worker_;
    std::atomic<bool> cancelled_{false};
    std::optional<Script::MapScriptBuildResult> result_;
    std::filesystem::path workDir_;
};

// 本次保存的改动不影响游戏脚本时返回源地图脚本原字节。判定方式：触发器与脚本成员未变、
// 用源地图状态重新生成的脚本文本与本次相同；运行了模板时再用源状态完整构建，最终脚本也须相同。
// 任何一项不能证明时返回空，由调用方照常写入重建结果；不产生错误。联动测试副本这一次真去掉了 WarVK 对象时返回空；
// 源状态一律按正常保存（不省略对象）生成后比较。
[[nodiscard]] std::optional<std::vector<std::byte>> UnaffectedSourceScript(const MapSaveTask& task,
    const Script::MapScriptBuildRequest& request, const Script::MapScriptBuildResult& built,
    std::span<const MemberReplacement> prepared, std::string_view scriptMember, SourceScriptBuild& sourceBuild);

// 比较源脚本和本次脚本的函数签名（返回类型与参数类型），把不同之处写入诊断。
// 沿用源脚本时为消息，写入重建脚本时为警告。
void ReportSignatureChanges(std::span<const std::byte> source, std::span<const std::byte> saved,
    bool preserved, std::vector<Diagnostic>& diagnostics);

} // namespace War3Map::Services::ScriptPreservation
