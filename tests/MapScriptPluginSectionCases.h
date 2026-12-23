// 第三方插件的脚本段（清单 contributes.scriptSections）：由 MapScriptOverlayTests.cpp 包含，共用它的小夹具。
// 用 SDK 示例 welcometext 走完整的生成：插件加载时登记 → 按地图设置写段 → 写缓存 → 插件不在时按缓存插回，字节相同。

std::shared_ptr<const Plugins::PluginSavePackage> SamplePackage(std::string_view name, std::string_view mainLua = {}) {
    const auto root = std::filesystem::path(AUDASTRA_SDK_DIR) / "examples" / std::string(name);
    Plugins::PluginFiles files;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream input(entry.path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto* first = reinterpret_cast<const std::byte*>(text.data());
        files[entry.path().lexically_relative(root).generic_string()] = {first, first + text.size()};
    }
    if (!mainLua.empty()) {
        const auto* first = reinterpret_cast<const std::byte*>(mainLua.data());
        files["lua/main.lua"] = {first, first + mainLua.size()};
    }
    auto manifest = Plugins::ParsePluginManifest(files.at("plugin.json"));
    if (!manifest.Succeeded() || !manifest.value) throw std::runtime_error("sample manifest: " + manifest.diagnostics.front().message);
    return std::make_shared<const Plugins::PluginSavePackage>(Plugins::PluginSavePackage{std::move(*manifest.value), std::move(files)});
}

// 本作用域里假装加载了这个第三方插件，离开时还原。
class LoadedPlugin {
public:
    explicit LoadedPlugin(std::shared_ptr<const Plugins::PluginSavePackage> package) {
        const std::vector<Plugins::PluginManifest> manifests{package->manifest};
        Plugins::SetLoadedPluginSavePackages({package});
        Require(Plugins::SetRuntimePluginManifests(manifests).empty(), "register the plugin's members and sections");
        Plugins::SetLoadedThirdPartyPlugins({package->manifest.id});
    }
    ~LoadedPlugin() {
        Plugins::SetLoadedPluginSavePackages({});
        (void)Plugins::SetRuntimePluginManifests({});
        Plugins::SetLoadedThirdPartyPlugins({});
    }
    LoadedPlugin(const LoadedPlugin&) = delete;
    LoadedPlugin& operator=(const LoadedPlugin&) = delete;
};

void TestThirdPartyScriptSections() {
    constexpr std::string_view kSettings = "audastra\\welcometext\\settings.json";
    constexpr std::string_view kCache = "audastra\\welcometext\\script-sections.json";
    Scratch scratch;
    Write(scratch.Path() / "ui/config", "base\n");
    Write(scratch.Path() / "ui/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,整数,integer\n");
    Write(scratch.Path() / "ui/base/event.txt", "[TimerEvent]\n");
    Write(scratch.Path() / "ui/base/condition.txt", "[AndMultiple]\nreturns=boolean\n");
    Write(scratch.Path() / "ui/base/action.txt", "[DoNothing]\n");
    Write(scratch.Path() / "ui/base/call.txt", "[GetLastCreated]\nreturns=unit\n");
    auto catalog = Trigger::UiCatalog::Load(scratch.Path());
    Require(catalog.Succeeded(), "synthetic UI catalog should load");
    const auto bytes = [](std::string_view text) {
        const auto* first = reinterpret_cast<const std::byte*>(text.data());
        return std::vector<std::byte>(first, first + text.size());
    };
    const std::vector<MapArchiveMember> members{{"war3map.w3i", SettingsWithoutRandomTables()},
        {"war3mapUnits.doo", MapDataFixtures::EmptyUnitsV8Sub11()}, {"war3map.doo", MapDataFixtures::EmptyDoodadsV8Sub11()},
        {"war3map.w3e", FlatTerrain()}};
    const auto path = scratch.Path() / "plugin-sections.mpq";
    Require(WriteVerifiedArchive(path, members).Succeeded(), "write synthetic archive");
    auto archive = MapArchiveSession::Open(path);
    Require(archive.Succeeded(), "open synthetic archive");
    Trigger::TriggerDocument triggers;
    const auto build = [&](std::vector<MemberReplacement> edits) {
        Script::MapScriptBuildRequest request;
        request.archive = &*archive.value; request.triggers = &triggers; request.catalog = &*catalog.value;
        request.compile = false;
        request.editedMapMembers = std::move(edits);
        return Script::BuildMapScript(request);
    };
    const auto has = [](const Script::MapScriptBuildResult& result, std::string_view code, std::string_view text = {}) {
        for (const auto* list : {&result.diagnostics, &result.generated.diagnostics})
            for (const auto& diagnostic : *list)
                if (diagnostic.code == code && diagnostic.message.find(text) != std::string::npos) return true;
        return false;
    };
    const auto settings = bytes("{\"text\":\"欢迎\\\"来玩\\\"\",\"delay\":1.5,\"seconds\":8}");
    const auto plain = build({});
    Require(plain.Succeeded(), "a map without plugins builds");

    std::string withPlugin;
    std::vector<std::byte> cache;
    {
        LoadedPlugin loaded(SamplePackage("welcometext"));
        const auto owned = Plugins::RuntimeOwnedMembers();
        Require(owned->AffectsScript(kSettings) && owned->FindByMember(kSettings)->item.scriptInput && owned->FindByMember(kCache),
            "the member a section reads forces a script rebuild and is captured with the script inputs");
        // 图里还没有插件的数据：一个字节都不多写，也不留缓存。
        const auto untouched = build({});
        Require(untouched.Succeeded() && untouched.generated.text == plain.generated.text && untouched.sectionCaches.empty(),
            "a map without the plugin's data stays byte-identical");
        // 有成员但没填文字：段不写，缓存照记（记下输入，插件不在时才知道没有要插回的）。
        const auto empty = build({{std::string(kSettings), bytes("{}")}});
        Require(empty.Succeeded() && empty.generated.text == plain.generated.text && empty.sectionCaches.size() == 1
            && empty.sectionCaches.front().bytes.has_value(), "an empty section writes nothing but is recorded");
        const auto built = build({{std::string(kSettings), settings}});
        Require(built.Succeeded(), built.diagnostics.empty() ? "the sample section builds" : built.diagnostics.front().message.c_str());
        withPlugin = built.generated.text;
        const auto function = withPlugin.find("function welcometext_Show takes nothing returns nothing");
        const auto main = withPlugin.find("function main takes nothing returns nothing");
        const auto call = withPlugin.find("    call TimerStart(CreateTimer(), 1.5, false, function welcometext_Show)");
        Require(function != std::string::npos && function < main && main < call && call != std::string::npos
            && withPlugin.find("call DisplayTimedTextToForce(GetPlayersAll(), 8, \"欢迎\\\"来玩\\\"\")") != std::string::npos,
            "the section's lines land at their anchors with the author's settings");
        Require(built.sectionCaches.size() == 1 && built.sectionCaches.front().member == kCache && built.sectionCaches.front().bytes.has_value(),
            "the section cache is written");
        cache = *built.sectionCaches.front().bytes;
        const auto parsed = Script::ParseScriptSectionCache(cache, "welcometext");
        Require(parsed.Succeeded() && parsed.value->pluginVersion == "1.0.0" && parsed.value->sections.size() == 1
            && parsed.value->sections.front().inputs.contains(std::string(kSettings)), "the cache records the package version and inputs");
        // 设置不合插件自己的描述：拒绝，不用半份设置生成。
        const auto invalid = build({{std::string(kSettings), bytes("{\"seconds\":900}")}});
        Require(!invalid.Succeeded() && has(invalid, "PLUGIN_SCRIPT_SECTION_FAILED"), "settings outside the schema are refused");
    }
    // 插件不在（没装、停用后重开）：按缓存原样插回，脚本和插件在时逐字节相同；设置在别处改过就拒绝。
    const auto absent = build({{std::string(kSettings), settings}, {std::string(kCache), cache}});
    Require(absent.Succeeded() && absent.generated.text == withPlugin && has(absent, "PLUGIN_SCRIPT_CACHE_USED"),
        "without the plugin the cached lines are inserted byte for byte");
    const auto changed = build({{std::string(kSettings), bytes("{}")}, {std::string(kCache), cache}});
    Require(!changed.Succeeded() && has(changed, "PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED"), "a changed member without the plugin is refused");

    // 插件更新后不再写脚本段（清单里去掉了声明）：旧版留下的段和缓存不再写，设置改了也能保存。
    {
        auto package = std::make_shared<Plugins::PluginSavePackage>(*SamplePackage("welcometext"));
        package->manifest.contributes.scriptSections.clear();
        LoadedPlugin loaded(package);
        const auto retired = build({{std::string(kSettings), bytes("{}")}, {std::string(kCache), cache}});
        Require(retired.Succeeded() && retired.generated.text == plain.generated.text && has(retired, "PLUGIN_SCRIPT_CACHE_RETIRED")
            && !has(retired, "PLUGIN_SCRIPT_CACHE_USED"), "a loaded plugin without a section no longer gets its old lines back");
        Require(retired.sectionCaches.size() == 1 && retired.sectionCaches.front().member == kCache && !retired.sectionCaches.front().bytes,
            "and its old cache is removed from the map");
    }

    // 写坏的段：各给出原因，整次生成失败。
    const auto broken = [&](std::string_view body, std::string_view code, std::string_view text) {
        LoadedPlugin loaded(SamplePackage("welcometext", "return { checkText = function() end, showSection = function(input) " + std::string(body) + " end }"));
        const auto result = build({{std::string(kSettings), settings}});
        if (result.Succeeded() || !has(result, code, text))
            throw std::runtime_error("broken section not refused as expected: " + std::string(body));
    };
    constexpr std::string_view kFailed = "PLUGIN_SCRIPT_SECTION_FAILED";
    broken("error('坏了')", kFailed, "坏了");
    broken("return { anchors = { globals = { 'integer counter = 0' } } }", kFailed, "welcometext_ 开头");
    broken("return { anchors = { functions = { 'function Show takes nothing returns nothing', 'endfunction' } } }", kFailed, "welcometext_ 开头");
    broken("return { anchors = { main_end = { '//! import x.j' } } }", kFailed, "预处理命令");
    broken("return { anchors = { functions = { '  #include \"x.j\"' } } }", kFailed, "#include \"x.j\"");
    broken("return { anchors = { main_begin = { '/* 说明', '*/ #define DoNothing Other' } } }", kFailed, "#define DoNothing Other");
    broken("return { anchors = { main_end = { 'call DoNothing() //! external x' } } }", kFailed, "//! external x");
    broken("return { anchors = { globals = { 'endglobals' } } }", kFailed, "globals");
    broken("return { anchors = { middle = { 'call x()' } } }", kFailed, "middle");
    broken("return { anchors = { main_end = { ('x'):rep(300000) } } }", kFailed, {});
    broken("return { diagnostics = { { severity = 'error', code = 'WELCOMETEXT_NO', message = '不行' } } }", "WELCOMETEXT_NO", "不行");
    broken("return { diagnostics = { { severity = 'error', code = 'OTHER', message = '不行' } } }", kFailed, "WELCOMETEXT_");
    // 两次给出不同的结果：表的地址每个状态都不一样。
    broken("return { anchors = { main_end = { '// ' .. tostring({}) } } }", kFailed, "两次");
    // 合法的声明：全局变量带前缀，大小写不限，constant 和 array 都认。
    {
        LoadedPlugin loaded(SamplePackage("welcometext", "return { checkText = function() end, showSection = function(input) return { anchors = { globals = {"
            "'constant integer WelcomeText_COUNT = 3', 'integer array welcometext_list', '// 注释', '' } }, diagnostics = {"
            "{ severity = 'warning', code = 'WELCOMETEXT_NOTE', message = '提醒' } } } end }"));
        const auto result = build({{std::string(kSettings), settings}});
        Require(result.Succeeded() && result.generated.text.find("    constant integer WelcomeText_COUNT = 3") != std::string::npos
            && has(result, "WELCOMETEXT_NOTE"), "prefixed globals are accepted and warnings do not block");
    }
    // 注释和字符串里的 # 与 //! 只是文字。
    {
        LoadedPlugin loaded(SamplePackage("welcometext", "return { checkText = function() end, showSection = function(input) return { anchors = { main_end = {"
            "'// # 说明', '/*', '# 还在注释里', '*/', 'call DisplayTextToForce(GetPlayersAll(), \"#1 //! ok\")' } } } end }"));
        const auto result = build({{std::string(kSettings), settings}});
        Require(result.Succeeded() && result.generated.text.find("\"#1 //! ok\"") != std::string::npos,
            "comments and texts may contain the same characters");
    }
    // 要地形的段：写出时拿到地面。
    {
        auto package = std::make_shared<Plugins::PluginSavePackage>(*SamplePackage("welcometext",
            "return { checkText = function() end, showSection = function(input) return { anchors = { main_end = {"
            "'// ground ' .. audastra.format.fixed(input.terrain.west, 0 + 1) .. ' ' .. audastra.format.fixed(input.terrain.lowest, 1) } } } end }"));
        package->manifest.contributes.scriptSections.front().inputs.push_back(std::string(Script::kTerrainGroundInput));
        LoadedPlugin loaded(package);
        const auto result = build({{std::string(kSettings), settings}});
        Require(result.Succeeded() && result.generated.text.find("// ground -8192") != std::string::npos
            && result.sectionCaches.size() == 1, "a section that asks for the terrain gets it");
        const auto parsed = Script::ParseScriptSectionCache(*result.sectionCaches.front().bytes, "welcometext");
        Require(parsed.Succeeded() && parsed.value->sections.front().inputs.contains(std::string(Script::kTerrainGroundInput)),
            "the ground is recorded as an input");
    }
}
