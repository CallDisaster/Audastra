#pragma once

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/Script/ScriptPipeline.h"

#include <vector>

namespace War3Map::Services {

// 脚本重建失败时登记的现场（作者勾选上传后才读取）。按重要性排列，预算不够时后面的只在“未上传”清单里列名字：
// 各阶段文件、工具根清单、这次构建实际的注入与包含目录（$include、#include、注入 cfg 的来源）、
// 触发器 UI 库的数据根（现代 ui/、旧雪月 share/mpq/）、保存脚本。
// 只收这些目录，不扫整个工具根；地图所在文件夹（旧布局的第一个包含根）可能放着作者别的文件，不收。
// 附件名在工具根里的是 "toolchain/<相对工具根的路径>"，别处的按类别编号，不带本机绝对路径。
[[nodiscard]] std::vector<Feedback::EvidenceSource> ScriptBuildEvidenceSources(const Script::ToolchainOptions& toolchain);

} // namespace War3Map::Services
