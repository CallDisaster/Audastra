#pragma once

#include "EditorProject.h"

#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/UiLibrary/UiLibrary.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace War3Map::QtProject {

// 打开地图时在工作线程里先做完的触发器读取，分两段：目录（只依赖数据根，可与读地图同时进行）和解析（需要 WTG/WCT）。
// 只用传入的数据，不碰工程、设置或界面；EditorProject::LoadTriggers(&prepared) 在界面线程装上。
struct PreparedTriggerLoad {
    std::filesystem::path uiRoot;
    std::shared_ptr<const Game::WorldEditStrings> strings;
    std::vector<std::string> mapOnly;
    // 目录：与 EditorProject::LoadEffectiveUiCatalog 同一规则。
    std::vector<UiLibrary::PackageInfo> packages;
    UiLibrary::GlobalSettings global;
    Result<Trigger::UiCatalog> catalog;
    // 解析：目录成功且 WTG/WCT 完整时才有 parsed；缺定义时按“仅本图启用”重试的结果放在 retried。
    Result<EditorProject::TriggerSource> source;
    std::optional<Result<Trigger::TriggerDocument>> parsed;
    std::optional<EditorProject::ParsedTriggers> retried;
    std::vector<std::string> retriedMapOnly;
};

// 第一段：发现函数库并载入有效层目录（storedSettings 是界面线程事先读好的本机启用设置）。
[[nodiscard]] PreparedTriggerLoad PrepareTriggerCatalog(std::filesystem::path uiRoot,
    std::shared_ptr<const Game::WorldEditStrings> strings, UiLibrary::GlobalSettings storedSettings,
    std::vector<std::string> mapOnly);
// 第二段：挂上字符串表后解析 WTG/WCT，缺定义时重试。目录失败或来源不完整时只记下来源，留给界面线程报告。
void PrepareTriggerParse(PreparedTriggerLoad& prepared, Result<EditorProject::TriggerSource> source);

} // namespace War3Map::QtProject
