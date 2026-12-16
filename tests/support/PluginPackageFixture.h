#pragma once
// 测试用：在本作用域里假装装了（或没装）官方插件包 warvk、作者关没关它的入口，离开作用域时还原（P3p）。
// 测试进程默认没有登记任何插件包，即 warvk 不在（等于以前不带 WarVK 的构建）。
// 只走 SetInstalledPluginPackagesForTesting / SetDisabledPluginEntries；须在建任何工具宿主、界面之前设好。
#include "War3MapCore/PluginEntries.h"
#include "WarVKLuaSource.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace War3Map::Testing {

enum class WarVKPackage { Absent, Present };
enum class WarVKEntries { Shown, DisabledByUser };

class PluginPackageFixture final {
public:
    // Present 时在临时目录放一个只有 plugin.json 的 warvk 包（插件目录要读清单），不带渲染后端和 Skill。
    // mapSettingsSchema：给了就当包里带地图设置描述（R4，存 audastra\warvk.ini）。
    explicit PluginPackageFixture(WarVKPackage package, WarVKEntries entries = WarVKEntries::Shown,
        std::shared_ptr<const std::vector<std::byte>> mapSettingsSchema = {})
        : packages_(Plugins::RegisteredInstalledPluginPackages()), disabled_(Plugins::DisabledPluginEntries()) {
        Plugins::InstalledPluginPackages registered;
        if (package == WarVKPackage::Present) {
            // 包里的 Lua（脚本段、联动命令）从源码读；不在时编辑器不调它，留着不清。
            UseWarVKLuaFromSource();
            registered.packages.push_back(MinimalPackage());
            if (mapSettingsSchema)
                registered.packages.back().mapSettings = Plugins::InstalledMapSettings{"WarVK", "audastra\\warvk.ini", std::move(mapSettingsSchema)};
        }
        Apply(std::move(registered), entries);
    }
    // 指定完整的登记结果（带包根、渲染后端、Skill 路径）；目录由调用方准备。
    explicit PluginPackageFixture(Plugins::InstalledPluginPackages registered, WarVKEntries entries = WarVKEntries::Shown)
        : packages_(Plugins::RegisteredInstalledPluginPackages()), disabled_(Plugins::DisabledPluginEntries()) {
        Apply(std::move(registered), entries);
    }
    ~PluginPackageFixture() {
        Plugins::SetInstalledPluginPackagesForTesting(std::move(packages_));
        Plugins::SetDisabledPluginEntries(std::move(disabled_));
        if (!scratch_.empty()) {
            std::error_code error;
            std::filesystem::remove_all(scratch_, error);
        }
    }
    PluginPackageFixture(const PluginPackageFixture&) = delete;
    PluginPackageFixture& operator=(const PluginPackageFixture&) = delete;

private:
    void Apply(Plugins::InstalledPluginPackages registered, WarVKEntries entries) {
        Plugins::SetInstalledPluginPackagesForTesting(std::move(registered));
        auto disabled = disabled_;
        disabled.erase(std::remove(disabled.begin(), disabled.end(), std::string(Plugins::kWarVKPluginId)), disabled.end());
        if (entries == WarVKEntries::DisabledByUser) disabled.emplace_back(Plugins::kWarVKPluginId);
        Plugins::SetDisabledPluginEntries(std::move(disabled));
    }

    Plugins::InstalledPluginPackage MinimalPackage() {
        static std::atomic<unsigned> sequence{0};
        scratch_ = std::filesystem::temp_directory_path()
            / ("audastra-warvk-fixture-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-"
                + std::to_string(sequence.fetch_add(1)));
        const auto root = scratch_ / "warvk";
        std::filesystem::create_directories(root);
        std::ofstream(root / "plugin.json", std::ios::binary)
            << R"({"schema":1,"id":"warvk","name":"WarVK","version":"0.0.0","api":"^1.0",)"
               R"("unsafe":{"hooks":[{"target":"mapTest.prepare","mode":"before","reason":"联动配对"}]}})";
        Plugins::InstalledPluginPackage package{std::string(Plugins::kWarVKPluginId), "0.0.0", root, {}, {}, std::nullopt};
        // 和随包清单一样声明 mapTest.prepare 的“调用前”hook（编辑器按它挂 WarVK 的联动配对）。
        package.hooks.push_back({"mapTest.prepare", Plugins::PluginHookMode::Before, "联动配对", 0});
        // 原生 Agent 工具：读源码里 plugins/warvk/tools/ 的描述，和随包的一样（缺了或坏了直接让测试失败）。
#ifdef AUDASTRA_WARVK_PACKAGE_SOURCE
        for (const auto name : Plugins::OfficialNativeToolNames(Plugins::kWarVKPluginId)) {
            std::ifstream file(std::filesystem::path(AUDASTRA_WARVK_PACKAGE_SOURCE) / "tools" / (std::string(name) + ".json"), std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            std::vector<std::byte> bytes(text.size());
            std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
            auto tool = Plugins::ParseInstalledNativeTool(bytes);
            if (!tool.Succeeded() || !tool.value) throw std::runtime_error("plugins/warvk/tools/" + std::string(name) + ".json 读不了或不合法");
            package.nativeTools.push_back(std::move(*tool.value));
        }
#endif
        return package;
    }

    Plugins::InstalledPluginPackages packages_;
    std::vector<std::string> disabled_;
    std::filesystem::path scratch_;
};

} // namespace War3Map::Testing
