#include "War3MapCore/Services/ScriptBuildEvidence.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Script/ScriptFrameworkInputs.h"
#include "War3MapCore/Script/ScriptToolchainLayout.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <cwchar>
#include <optional>
#include <string>

namespace War3Map::Services {
namespace {

using Feedback::EvidenceKind;
using Feedback::EvidenceSource;

bool SamePath(const std::filesystem::path& left, const std::filesystem::path& right) {
    return _wcsicmp(left.generic_wstring().c_str(), right.generic_wstring().c_str()) == 0;
}

// 规范化后的非空路径段（末尾分隔符不算一段）。
std::vector<std::filesystem::path> Parts(const std::filesystem::path& path) {
    std::vector<std::filesystem::path> parts;
    for (const auto& part : path.lexically_normal()) if (!part.empty()) parts.push_back(part);
    return parts;
}

// root 之下（含 root 本身）时返回相对路径（root 本身为空路径）；按路径段比较、忽略大小写，不访问磁盘。
std::optional<std::filesystem::path> RelativeInside(const std::filesystem::path& path, const std::filesystem::path& root) {
    const auto parts = Parts(path), base = Parts(root);
    if (base.empty() || parts.size() < base.size()) return std::nullopt;
    for (std::size_t i = 0; i < base.size(); ++i) if (!SamePath(parts[i], base[i])) return std::nullopt;
    std::filesystem::path relative;
    for (std::size_t i = base.size(); i < parts.size(); ++i) relative /= parts[i];
    return relative;
}

class Builder {
public:
    explicit Builder(std::filesystem::path installRoot) : installRoot_(std::move(installRoot)) {}

    // 同一目录只登记一次；名字相同的附件在收集时也只上传一份，嵌套目录不会重复上传。
    void Tree(const std::filesystem::path& root, std::string role, std::string_view fallback,
        std::vector<std::string> extensions, std::uint32_t depth) {
        if (root.empty()) return;
        const auto normal = root.lexically_normal();
        for (const auto& seen : roots_) if (SamePath(seen, normal)) return;
        roots_.push_back(normal);
        sources_.push_back({EvidenceKind::Tree, std::move(role), Name(normal, fallback), normal, {}, std::move(extensions), depth});
    }
    void Add(EvidenceSource source) { sources_.push_back(std::move(source)); }
    [[nodiscard]] std::vector<EvidenceSource> Take() { return std::move(sources_); }

private:
    std::string Name(const std::filesystem::path& root, std::string_view fallback) {
        if (!installRoot_.empty())
            if (const auto relative = RelativeInside(root, installRoot_)) {
                const auto text = IO::GenericPathUtf8(*relative);
                return text.empty() ? std::string("toolchain") : "toolchain/" + text;
            }
        return std::string(fallback) + "-" + std::to_string(++outside_);
    }

    std::filesystem::path installRoot_;
    std::vector<std::filesystem::path> roots_;
    std::vector<EvidenceSource> sources_;
    std::size_t outside_ = 0;
};

} // namespace

std::vector<EvidenceSource> ScriptBuildEvidenceSources(const Script::ToolchainOptions& toolchain) {
    const auto installRoot = toolchain.toolRoot.empty() ? std::filesystem::path{}
        : Script::ScriptToolchainInstallRoot(toolchain.toolRoot).lexically_normal();
    Builder builder(installRoot);
    if (!toolchain.workDir.empty())
        builder.Add({EvidenceKind::Tree, "script-stage", "script", toolchain.workDir, {}, {}, 2, 32ull * 1024 * 1024});
    // 只用游戏目录保存时没有工具文件可收；游戏目录里是作者自己的东西（地图、录像、配置），一样都不碰。
    if (Trigger::UiCatalog::IsGameRoot(installRoot)) return builder.Take();
    if (!installRoot.empty())
        builder.Add({EvidenceKind::Listing, "toolchain-listing", "toolchain-files.txt", installRoot, {}, {}, 8});

    // 这次构建实际的注入与包含目录。旧雪月的 jass/ 一类函数库目录里包深达五六层
    // （如 XueYue/SystemLibs/GarbageCollect/init.j），按 8 层收。注入目录收 cfg（函数名清单）与同名
    // 脚本；只做包含的目录（系统包含目录可能是整个 plugin/）只收 #include/$include 会读的 .j/.h/.i。
    const Script::ScriptFrameworkInputs* framework = toolchain.frameworkInputs.get();
    const Script::ScriptUserSourcePlan* plan = framework ? &framework->entryPlan : nullptr;
    const Script::ScriptToolchainLayout* layout = toolchain.layout ? toolchain.layout.get() : framework ? &framework->layout : nullptr;
    const auto mapFolder = [plan](const std::filesystem::path& path) {
        return plan && !plan->mapDirectory.empty() && SamePath(path.lexically_normal(), plan->mapDirectory.lexically_normal());
    };
    const auto trees = [&](const std::vector<std::filesystem::path>& roots, const std::vector<std::string>& extensions) {
        for (const auto& root : roots)
            if (!mapFolder(root)) builder.Tree(root, "script-include", "include", extensions, 8);
    };
    const std::vector<std::string> injected{".j", ".cfg", ".lua", ".h", ".i"};
    const std::vector<std::string> included{".j", ".h", ".i"};
    if (plan) trees(plan->orderedInjectionRoots, injected);
    trees(toolchain.jassDirs, injected);
    if (plan) trees(plan->orderedUserIncludes, included);

    // 触发器 UI 库：数据根下各层的定义文件，“包名/ui/TriggerData.txt”这种多一层的旧式包也在 6 层之内。
    const auto uiSource = plan && !plan->uiRoot.empty() ? plan->uiRoot
        : !toolchain.uiRoot.empty() ? Trigger::UiCatalog::ResolveUiRoot(toolchain.uiRoot)
        : !installRoot.empty() ? Trigger::UiCatalog::ResolveUiRoot(installRoot) : std::filesystem::path{};
    builder.Tree(uiSource, "ui-library", "ui", {".txt", ".lua", ".j", ".ini", ".cfg", ""}, 6);

    if (plan) trees(plan->orderedSystemIncludes, included);
    if (layout) trees(layout->systemIncludes, included);
    else if (!installRoot.empty())
        trees({installRoot / "plugin" / "wave" / "include", installRoot / "compiler" / "include"}, included);

    if (!installRoot.empty())
        for (const auto* relative : {"share/script/compile", "compiler/script"})
            builder.Tree(installRoot / relative, "toolchain", "toolchain", {".lua"}, 2);
    return builder.Take();
}

} // namespace War3Map::Services
