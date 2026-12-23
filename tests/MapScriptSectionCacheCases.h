// 脚本段缓存（插件 P2）的用例；由 MapScriptOverlayTests.cpp 在匿名命名空间里包含，沿用那里的辅助函数。
// 不在这里包含任何头文件。
//
// 插件在时写缓存、停用时照写、联动副本不写；插件不在时按缓存原样插回，脚本与插件在时逐字节相同；
// 地形地面变了只提醒，插件自己的成员变了拒绝；没有缓存时记下缺段（保存层再决定拒不拒）；
// 空记录、坏缓存、语言不对、非 UTF-8 文本各有去处。同一套机制对任何登记了段的插件都成立（demo 插件）。

// 缓存字节的金哈希（原创 WarVK 输入，见 TestScriptSectionCache；文件字节的 SHA-256）。改了格式或段文本才会变；
// 不一致时把实际字节写到临时目录供比对。置空则只打印实际值，不判定。
constexpr std::string_view kWarVKSectionCacheSha256 = "32fe58b7b8e5875a961e7e985283779b16da53de9b98a3255e3185a74240f293";

std::vector<std::byte> CacheBytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return std::vector<std::byte>(first, first + text.size());
}

std::string CacheText(const std::vector<std::byte>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

const Diagnostic* FindDiagnostic(const Script::MapScriptBuildResult& result, std::string_view code) {
    for (const auto* list : {&result.diagnostics, &result.generated.diagnostics})
        for (const auto& diagnostic : *list)
            if (diagnostic.code == code) return &diagnostic;
    return nullptr;
}

void RequireDiagnostic(const Script::MapScriptBuildResult& result, std::string_view code, std::string_view subsystem,
    DiagnosticSeverity severity, const char* reason) {
    const auto* diagnostic = FindDiagnostic(result, code);
    if (!diagnostic || diagnostic->subsystem != subsystem || diagnostic->severity != severity) {
        std::string actual = diagnostic ? diagnostic->subsystem : std::string("(missing)");
        std::string codes;
        for (const auto* list : {&result.diagnostics, &result.generated.diagnostics})
            for (const auto& item : *list) codes += " " + item.code;
        throw std::runtime_error(std::string(reason) + ": " + std::string(code) + " subsystem=" + actual + " codes:" + codes);
    }
}

void RequireBuilt(const Script::MapScriptBuildResult& result, const char* reason) {
    if (result.Succeeded()) return;
    std::string codes;
    for (const auto* list : {&result.diagnostics, &result.generated.diagnostics})
        for (const auto& item : *list) codes += " " + item.code;
    throw std::runtime_error(std::string(reason) + " does not build:" + codes);
}

void TestScriptSectionCache() {
    Scratch scratch;
    Write(scratch.Path() / "ui/config", "base\n");
    Write(scratch.Path() / "ui/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,整数,integer\n");
    Write(scratch.Path() / "ui/base/event.txt", "[TimerEvent]\n");
    Write(scratch.Path() / "ui/base/condition.txt", "[AndMultiple]\nreturns=boolean\n");
    Write(scratch.Path() / "ui/base/action.txt", "[DoNothing]\n");
    Write(scratch.Path() / "ui/base/call.txt", "[GetLastCreated]\nreturns=unit\n");
    auto catalog = Trigger::UiCatalog::Load(scratch.Path());
    Require(catalog.Succeeded(), "synthetic UI catalog should load");
    int archiveIndex = 0;
    const auto archiveWith = [&](std::vector<MapArchiveMember> extra) {
        std::vector<MapArchiveMember> members{{"war3map.w3i", SettingsWithoutRandomTables()},
            {"war3mapUnits.doo", MapDataFixtures::EmptyUnitsV8Sub11()}, {"war3map.doo", MapDataFixtures::EmptyDoodadsV8Sub11()},
            {"war3map.w3e", FlatTerrain()}};
        members.insert(members.end(), extra.begin(), extra.end());
        const auto path = scratch.Path() / ("cache-" + std::to_string(++archiveIndex) + ".mpq");
        Require(WriteVerifiedArchive(path, members).Succeeded(), "write section cache fixture archive");
        auto opened = MapArchiveSession::Open(path);
        Require(opened.Succeeded() && opened.value, "open section cache fixture archive");
        return std::make_shared<MapArchiveSession>(std::move(*opened.value));
    };
    Trigger::TriggerDocument triggers;
    const auto request = [&](const MapArchiveSession& archive, bool warvkPresent) {
        Script::MapScriptBuildRequest value;
        value.archive = &archive; value.triggers = &triggers; value.catalog = &*catalog.value; value.compile = false;
        value.pluginPresent = [warvkPresent](std::string_view id) { return id != Plugins::kWarVKPluginId || warvkPresent; };
        return value;
    };
    constexpr std::string_view kCacheMember = "audastra\\warvk\\script-sections.json";
    constexpr std::string_view kWarVKSections = "plugin:warvk/Script.Sections";
    // 原创输入：镜头、天空模型（路径带反斜杠进 JASS 字符串）、云海（要地形地面）、一盏点光。
    const std::string_view warvk =
        "schema=1\n"
        "camera.limits=300000,4\n"
        "sky.model=Environment\\Sky\\BlizzardSky\\BlizzardSky.mdl\n"
        "cloud.sea=500,0.5\n"
        "light.point.3=128,-64.5,200,700,1,0.2,0.1,2\n";
    const auto plain = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}});

    // 1. 插件在：写一份缓存；字节确定、可往返，锚点文本就是脚本里那几行。
    const auto present = Script::BuildMapScript(request(*plain, true));
    RequireBuilt(present, "WarVK present");
    Require(present.sectionCaches.size() == 1 && present.sectionCaches[0].pluginId == "warvk"
            && present.sectionCaches[0].member == kCacheMember && present.sectionCaches[0].bytes,
        "a present plugin writes its section cache");
    const auto cacheBytes = *present.sectionCaches[0].bytes;
    const auto cacheText = CacheText(cacheBytes);
    Require(!cacheText.empty() && cacheText.back() == '\n' && cacheText.find('\r') == std::string::npos
            && cacheText.find("\"plugin_version\": \"builtin\"") != std::string::npos
            && cacheText.find("\"format\": 1") != std::string::npos,
        "cache bytes use LF, end with a newline and record the builtin version");
    // 键按字节序：anchors < id < inputs < language，format < plugin < plugin_version < sections。
    Require(cacheText.find("\"anchors\"") < cacheText.find("\"id\"") && cacheText.find("\"id\"") < cacheText.find("\"inputs\"")
            && cacheText.find("\"inputs\"") < cacheText.find("\"language\"")
            && cacheText.find("\"format\"") < cacheText.find("\"plugin\"") && cacheText.find("\"plugin_version\"") < cacheText.find("\"sections\""),
        "cache keys are sorted");
    const auto parsed = Script::ParseScriptSectionCache(cacheBytes, "warvk");
    Require(parsed.Succeeded() && parsed.value && parsed.value->pluginVersion == "builtin" && parsed.value->sections.size() == 1,
        "cache parses back");
    const auto& section = parsed.value->sections.front();
    Require(section.id == Script::kWarVKScriptSectionId && section.language == "jass" && section.inputs.size() == 2
            && section.inputs.contains("audastra\\warvk.ini") && section.inputs.at("audastra\\warvk.ini")
            && section.inputs.contains(std::string(Script::kTerrainGroundInput)) && section.inputs.at(std::string(Script::kTerrainGroundInput)),
        "cache records the settings member and the terrain ground the cloud sea needs");
    std::size_t written = 0;
    for (const auto& text : section.anchors) {
        if (text.empty()) continue;
        ++written;
        Require(present.generated.text.find(text) != std::string::npos, "every cached anchor text is in the generated script");
    }
    Require(written >= 3 && section.anchors[static_cast<std::size_t>(Script::ScriptAnchor::Globals)].find("AudastraWarVK") != std::string::npos,
        "WarVK writes globals and main-time lines");
    const auto reserialized = Script::SerializeScriptSectionCache(*parsed.value);
    Require(reserialized.Succeeded() && reserialized.value && *reserialized.value == cacheBytes, "cache bytes round-trip exactly");
    const auto again = Script::BuildMapScript(request(*plain, true));
    Require(again.sectionCaches.size() == 1 && again.sectionCaches[0].bytes == std::optional(cacheBytes), "same inputs write the same bytes");
    const auto digest = Sha256(cacheBytes);
    Require(digest.Succeeded() && digest.value, "hash section cache");
    if (kWarVKSectionCacheSha256.empty()) {
        std::cout << "WARVK_SECTION_CACHE_SHA256=" << *digest.value << '\n';
    } else if (*digest.value != kWarVKSectionCacheSha256) {
        const auto out = std::filesystem::temp_directory_path() / "audastra-warvk-script-sections.json";
        std::ofstream(out, std::ios::binary).write(cacheText.data(), static_cast<std::streamsize>(cacheText.size()));
        throw std::runtime_error("WarVK section cache bytes changed: sha256=" + *digest.value + " actual written to " + out.string());
    }

    // 2. 停用只关入口：装上 warvk 包、关掉入口，数据通路照常，缓存字节相同。
    {
        const War3Map::Testing::PluginPackageFixture warvkOff(War3Map::Testing::WarVKPackage::Present,
            War3Map::Testing::WarVKEntries::DisabledByUser);
        Require(Plugins::PluginPresent(Plugins::kWarVKPluginId) && !Plugins::PluginEntriesShown(Plugins::kWarVKPluginId),
            "warvk installed with entries off");
        auto byDefault = request(*plain, true);
        byDefault.pluginPresent = {};
        const auto disabled = Script::BuildMapScript(byDefault);
        Require(disabled.Succeeded() && disabled.generated.text == present.generated.text && disabled.sectionCaches.size() == 1
                && disabled.sectionCaches[0].bytes == std::optional(cacheBytes),
            "a disabled plugin is still present: same script, same cache");
    }

    // 3. 联动副本去掉了点光，段文本不能当缓存。
    {
        auto linked = request(*plain, true);
        linked.omitWarVKObjects = true;
        const auto built = Script::BuildMapScript(linked);
        Require(built.Succeeded() && built.omittedWarVKObjects == 1 && built.sectionCaches.empty(), "the live link copy writes no cache");
    }

    // 4. 插件不在、图里有缓存：原样插回，脚本逐字节相同；缓存不由不在的插件改写。
    const auto withCache = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}, {std::string(kCacheMember), cacheBytes}});
    const auto absent = Script::BuildMapScript(request(*withCache, false));
    RequireBuilt(absent, "WarVK absent with cache");
    Require(absent.generated.text == present.generated.text, "the replayed script equals the present plugin's script byte for byte");
    Require(absent.sectionCaches.empty() && absent.missingSectionPlugins.empty(), "an absent plugin writes no cache and misses nothing");
    RequireDiagnostic(absent, "PLUGIN_SCRIPT_CACHE_USED", kWarVKSections, DiagnosticSeverity::Info, "replay is noted for the plugin");
    const auto presentOnCache = Script::BuildMapScript(request(*withCache, true));
    Require(presentOnCache.Succeeded() && presentOnCache.generated.text == present.generated.text && presentOnCache.sectionCaches.size() == 1
            && presentOnCache.sectionCaches[0].bytes == std::optional(cacheBytes),
        "a present plugin regenerates the same cache over an existing one");

    // 5. 插件不在、地形地面变了：照样插回缓存里的旧盒子，提醒可能过时。
    {
        auto moved = request(*withCache, false);
        moved.editedMapMembers = {{"war3map.w3e", FlatTerrain(0.0f, 0.0f)}};
        const auto built = Script::BuildMapScript(moved);
        RequireBuilt(built, "WarVK absent after a terrain change");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INPUT_CHANGED", kWarVKSections, DiagnosticSeverity::Warning,
            "a changed terrain ground warns for the plugin");
        // 0.6.0 起正式版随包带官方插件：提示按名字称呼，怎么更新说“在带着它的编辑器里保存一次”。
        const auto* changed = FindDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INPUT_CHANGED");
        Require(changed->message.find("插件“WarVK”") != std::string::npos && changed->message.find("预览版") == std::string::npos
                && changed->message.find("带着它的编辑器里保存一次") != std::string::npos,
            "the stale-section warning names the official plugin and how to refresh it");
        const std::string oldBox = "localFog.createBox;r:0;r:0;r:200;r:24576";
        const std::string newBox = "localFog.createBox;r:8192;r:8192;r:200;r:24576";
        auto movedPresent = request(*plain, true);
        movedPresent.editedMapMembers = moved.editedMapMembers;
        const auto regenerated = Script::BuildMapScript(movedPresent);
        Require(built.generated.text.find(oldBox) != std::string::npos && built.generated.text.find(newBox) == std::string::npos
                && regenerated.Succeeded() && regenerated.generated.text.find(newBox) != std::string::npos,
            "the cached box is replayed as it was, the present plugin would regenerate it");
    }

    // 6. 插件不在、它自己的成员变了：不能插回，拒绝。
    {
        auto changed = request(*withCache, false);
        changed.editedMapMembers = {{"audastra\\warvk.ini", CacheBytes("schema=1\ncamera.limits=1,1\n")}};
        const auto built = Script::BuildMapScript(changed);
        Require(!built.Succeeded(), "a changed plugin member refuses the build");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED", kWarVKSections, DiagnosticSeverity::Error,
            "a changed plugin member is named for the plugin");
    }

    // 7. 插件不在、没有缓存：生成照常，但记下缺段，脚本里没有 WarVK。
    {
        const auto built = Script::BuildMapScript(request(*plain, false));
        Require(built.Succeeded() && built.missingSectionPlugins == std::vector<std::string>{"warvk"}
                && built.generated.text.find("warvk:v1") == std::string::npos && built.sectionCaches.empty(),
            "without a cache the missing section is recorded");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_MISSING", kWarVKSections, DiagnosticSeverity::Info, "missing cache is noted");
    }

    // 8. lua 段带锚点文本：解析就拒绝（Lua 生成不经过锚点，插回会被静默丢掉）。JASS 段要插进 Lua 脚本：语言不对，拒绝。
    //    坏缓存、引用不认识的输入、没覆盖登记的输入、多出或缺了登记的段：拒绝。
    {
        auto lua = *parsed.value;
        lua.sections.front().language = "lua";
        const auto luaBytes = Script::SerializeScriptSectionCache(lua);
        Require(luaBytes.Succeeded() && luaBytes.value, "serialize lua cache");
        const auto reparsed = Script::ParseScriptSectionCache(*luaBytes.value, "warvk");
        Require(!reparsed.Succeeded() && !reparsed.diagnostics.empty() && reparsed.diagnostics.front().code == "PLUGIN_SCRIPT_CACHE_INVALID",
            "a lua section with anchor text is not a valid cache");
        const auto archive = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}, {std::string(kCacheMember), *luaBytes.value}});
        const auto built = Script::BuildMapScript(request(*archive, false));
        Require(!built.Succeeded(), "a lua section with anchor text refuses the build");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INVALID", kWarVKSections, DiagnosticSeverity::Error, "the lua anchor text is named");
    }
    {
        Script::LuaMapBuildProfile luaProfile;
        auto luaRequest = request(*withCache, false);
        luaRequest.luaTarget = &luaProfile;
        const auto built = Script::BuildMapScript(luaRequest);
        Require(!built.Succeeded(), "a JASS cache cannot be replayed into a Lua script");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_LANGUAGE", kWarVKSections, DiagnosticSeverity::Error, "language mismatch is named");
        // WarVK 在时自己报 WARVK_LUA_UNSUPPORTED，编辑器的统一拒绝不重复报。
        auto presentLua = request(*withCache, true);
        presentLua.luaTarget = &luaProfile;
        const auto present = Script::BuildMapScript(presentLua);
        Require(!present.Succeeded() && FindDiagnostic(present, "WARVK_LUA_UNSUPPORTED")
                && !FindDiagnostic(present, "PLUGIN_SCRIPT_SECTION_LUA"),
            "WarVK reports its own Lua refusal once");
    }
    const auto refusedCache = [&](const Script::ScriptSectionCache& cache, std::string_view what) {
        const auto bytes = Script::SerializeScriptSectionCache(cache);
        Require(bytes.Succeeded() && bytes.value, ("serialize cache: " + std::string(what)).c_str());
        const auto archive = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}, {std::string(kCacheMember), *bytes.value}});
        const auto built = Script::BuildMapScript(request(*archive, false));
        Require(!built.Succeeded(), ("refused: " + std::string(what)).c_str());
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INVALID", kWarVKSections, DiagnosticSeverity::Error, std::string(what).c_str());
    };
    {
        auto bare = *parsed.value;
        bare.sections.front().inputs.clear();
        refusedCache(bare, "a section that records none of its registered inputs");
        auto partial = *parsed.value;
        partial.sections.front().inputs.erase("audastra\\warvk.ini");
        refusedCache(partial, "a section that leaves out a registered input");
        auto extra = *parsed.value;
        auto other = extra.sections.front();
        other.id = "other";
        extra.sections.push_back(other);
        refusedCache(extra, "a section id this editor never registered");
        auto missing = *parsed.value;
        missing.sections.clear();
        refusedCache(missing, "a cache without the registered section");
    }
    {
        const auto archive = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}, {std::string(kCacheMember), CacheBytes("{\"format\":1}")}});
        const auto built = Script::BuildMapScript(request(*archive, false));
        Require(!built.Succeeded(), "a broken cache refuses the build");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INVALID", kWarVKSections, DiagnosticSeverity::Error, "broken cache is named");
    }
    {
        auto foreign = *parsed.value;
        foreign.sections.front().inputs["audastra\\warvk\\other.ini"] = std::string(64, 'a');
        const auto foreignBytes = Script::SerializeScriptSectionCache(foreign);
        Require(foreignBytes.Succeeded() && foreignBytes.value, "serialize cache with an unknown input");
        const auto archive = archiveWith({{"audastra\\warvk.ini", CacheBytes(warvk)}, {std::string(kCacheMember), *foreignBytes.value}});
        const auto built = Script::BuildMapScript(request(*archive, false));
        Require(!built.Succeeded(), "a cache depending on an unregistered input refuses the build");
        RequireDiagnostic(built, "PLUGIN_SCRIPT_CACHE_INVALID", kWarVKSections, DiagnosticSeverity::Error, "unknown input is named");
    }

    // 9. 空记录：warvk.ini 一条指令都没有，照样写缓存（段的 anchors 为空），插件不在时插回空、允许。
    {
        const auto empty = archiveWith({{"audastra\\warvk.ini", CacheBytes("schema=1\n")}});
        const auto built = Script::BuildMapScript(request(*empty, true));
        Require(built.Succeeded() && built.sectionCaches.size() == 1 && built.sectionCaches[0].bytes
                && built.generated.text.find("warvk:v1") == std::string::npos,
            "a plugin with nothing to write still records an empty cache");
        const auto record = Script::ParseScriptSectionCache(*built.sectionCaches[0].bytes, "warvk");
        Require(record.Succeeded() && record.value && record.value->sections.size() == 1
                && std::all_of(record.value->sections[0].anchors.begin(), record.value->sections[0].anchors.end(),
                    [](const std::string& text) { return text.empty(); }),
            "the empty record has a section with no anchors");
        const auto cached = archiveWith({{"audastra\\warvk.ini", CacheBytes("schema=1\n")},
            {std::string(kCacheMember), *built.sectionCaches[0].bytes}});
        const auto replayed = Script::BuildMapScript(request(*cached, false));
        Require(replayed.Succeeded() && replayed.missingSectionPlugins.empty() && replayed.generated.text == built.generated.text,
            "an empty record replays as nothing and is allowed");
    }

    // 10. 插件在、warvk.ini 被删：旧缓存跟着删。
    {
        auto removed = request(*withCache, true);
        removed.removedMapMembers = {"audastra\\warvk.ini"};
        const auto built = Script::BuildMapScript(removed);
        Require(built.Succeeded() && built.sectionCaches.size() == 1 && built.sectionCaches[0].member == kCacheMember
                && !built.sectionCaches[0].bytes,
            "the cache goes away with the last script-affecting member");
    }

    // 11. 通用：任何登记了段的插件都一样（demo），缓存成员随登记自动归它；不合法的 UTF-8 文本不写缓存并提醒。
    {
        Plugins::OwnedMemberRegistry owned;
        Require(owned.Add("demo", "data", {"audastra\\demo\\data.ini", 64, "Demo", "X", "x", true, true, {}}).Succeeded(),
            "demo data member");
        class Echo final : public Script::ScriptSectionInstance {
        public:
            explicit Echo(std::string text) : text_(std::move(text)) {}
            void Emit(Script::ScriptAnchor anchor, Script::ScriptSectionWriter& out) const override {
                if (anchor == Script::ScriptAnchor::Functions) out.Line("// demo " + text_);
            }
        private:
            std::string text_;
        };
        Script::ScriptSectionRegistry sections(owned);
        Script::ScriptSection echo{"demo", "echo", {"audastra\\demo\\data.ini"}, {}};
        echo.prepare = [](const Script::ScriptSectionRequest& in) {
            Script::PreparedScriptSection prepared;
            if (!in.members.empty() && in.members.front())
                prepared.instance = std::make_shared<const Echo>(CacheText(*in.members.front()));
            return prepared;
        };
        Require(sections.Add(echo).Succeeded(), "demo section");
        const auto* cacheOwner = owned.FindByMember("audastra\\demo\\script-sections.json");
        Require(cacheOwner && cacheOwner->pluginId == "demo" && cacheOwner->id == Plugins::kScriptSectionCacheOwnedId,
            "registering a section registers the plugin's cache member");
        Script::ScriptSection greedy{"demo", "greedy", {"audastra\\demo\\script-sections.json"}, echo.prepare};
        const auto reserved = sections.Add(greedy);
        Require(!reserved.Succeeded() && reserved.diagnostics.front().code == "SCRIPT_SECTION_INPUT_RESERVED",
            "a section cannot read its own cache");
        Plugins::OwnedMemberRegistry coreOwned;
        Script::ScriptSectionRegistry coreSections(coreOwned);
        Require(coreSections.Add({"core", "probe", {}, echo.prepare}).Succeeded() && coreOwned.Entries().empty(),
            "core sections need no cache");

        const auto demoRequest = [&](const MapArchiveSession& archive, bool demoPresent) {
            auto value = request(archive, true);
            value.sections = &sections;
            value.pluginPresent = [demoPresent](std::string_view id) { return id != "demo" || demoPresent; };
            return value;
        };
        const auto demo = archiveWith({{"audastra\\demo\\data.ini", CacheBytes("hello")}});
        const auto demoPresent = Script::BuildMapScript(demoRequest(*demo, true));
        Require(demoPresent.Succeeded() && demoPresent.sectionCaches.size() == 1 && demoPresent.sectionCaches[0].bytes
                && demoPresent.sectionCaches[0].member == "audastra\\demo\\script-sections.json"
                && demoPresent.generated.text.find("// demo hello") != std::string::npos,
            "the demo plugin writes its own cache");
        const auto demoCached = archiveWith({{"audastra\\demo\\data.ini", CacheBytes("hello")},
            {"audastra\\demo\\script-sections.json", *demoPresent.sectionCaches[0].bytes}});
        const auto demoAbsent = Script::BuildMapScript(demoRequest(*demoCached, false));
        Require(demoAbsent.Succeeded() && demoAbsent.generated.text == demoPresent.generated.text,
            "the demo plugin's section replays byte for byte");

        const auto bad = archiveWith({{"audastra\\demo\\data.ini", CacheBytes("\xff\xfe")}});
        const auto badBuilt = Script::BuildMapScript(demoRequest(*bad, true));
        Require(badBuilt.Succeeded() && badBuilt.sectionCaches.empty(), "invalid UTF-8 section text writes no cache");
        RequireDiagnostic(badBuilt, "PLUGIN_SCRIPT_CACHE_NOT_UTF8", "plugin:demo/Script.Sections", DiagnosticSeverity::Warning,
            "invalid UTF-8 is a warning for the plugin");
        auto badOverCache = demoRequest(*demoCached, true);
        badOverCache.editedMapMembers = {{"audastra\\demo\\data.ini", CacheBytes("\xff\xfe")}};
        const auto stale = Script::BuildMapScript(badOverCache);
        Require(stale.Succeeded() && stale.sectionCaches.size() == 1 && !stale.sectionCaches[0].bytes,
            "an old cache is removed when the new text cannot be cached");

        // Lua 目标：插件有段要写就由编辑器统一拒绝（插件自己的 prepare 没报错也一样），不写缓存；没有段要写时不提。
        Script::LuaMapBuildProfile luaProfile;
        auto luaDemo = demoRequest(*demo, true);
        luaDemo.luaTarget = &luaProfile;
        const auto luaBuilt = Script::BuildMapScript(luaDemo);
        Require(!luaBuilt.Succeeded() && luaBuilt.sectionCaches.empty(), "a section with content refuses a Lua build");
        RequireDiagnostic(luaBuilt, "PLUGIN_SCRIPT_SECTION_LUA", "plugin:demo/Script.Sections", DiagnosticSeverity::Error,
            "the Lua refusal names the plugin");
        const auto noData = archiveWith({});
        auto luaNoData = demoRequest(*noData, true);
        luaNoData.luaTarget = &luaProfile;
        Require(!FindDiagnostic(Script::BuildMapScript(luaNoData), "PLUGIN_SCRIPT_SECTION_LUA"), "nothing to write, no Lua refusal");
    }

    // 12. 第三方插件不在：本编辑器没登记它的段，图里有它的缓存。按缓存记的输入核对后插回，位置按（0，插件 id）
    //     和登记的段交错；输入只能是它自己 audastra\<id>\ 下的成员或地形地面，插件版本要是 主.次.修订。
    {
        Script::ScriptAnchorTexts texts{};
        texts[0] = "a\nb\n";
        texts[1] = "c";
        Require(Script::ScriptAnchorLineCount(texts) == 3 && Script::ScriptAnchorLineCount(Script::ScriptAnchorTexts{}) == 0,
            "anchor lines count a last line without a newline");

        class Tagged final : public Script::ScriptSectionInstance {
        public:
            Tagged(std::string tag, std::string text) : tag_(std::move(tag)), text_(std::move(text)) {}
            void Emit(Script::ScriptAnchor anchor, Script::ScriptSectionWriter& out) const override {
                if (anchor != Script::ScriptAnchor::Functions) return;
                out.Line("// " + tag_ + " " + text_);
                out.Line("// " + tag_ + " end");
            }
        private:
            std::string tag_, text_;
        };
        const auto dataMember = [](std::string_view id) { return "audastra\\" + std::string(id) + "\\data.ini"; };
        const auto cacheMember = [](std::string_view id) { return "audastra\\" + std::string(id) + "\\script-sections.json"; };
        const auto addPlugin = [&](Plugins::OwnedMemberRegistry& owned, Script::ScriptSectionRegistry& registry, const std::string& id,
                                   std::string version) {
            Require(owned.Add(id, "data", {dataMember(id), 64, "Demo", "X", "x", true, true, {}}).Succeeded(), "third-party data member");
            Script::ScriptSection section{id, "echo", {dataMember(id)},
                [id](const Script::ScriptSectionRequest& in) {
                    Script::PreparedScriptSection prepared;
                    if (!in.members.empty() && in.members.front())
                        prepared.instance = std::make_shared<const Tagged>(id, CacheText(*in.members.front()));
                    return prepared;
                },
                std::move(version)};
            Require(registry.Add(std::move(section)).Succeeded(), "third-party section");
        };
        const auto noted = [](const Script::MapScriptBuildResult& built, std::string_view code, std::string_view subsystem) {
            const Diagnostic* found = nullptr;
            for (const auto* list : {&built.diagnostics, &built.generated.diagnostics})
                for (const auto& diagnostic : *list)
                    if (!found && diagnostic.code == code && diagnostic.subsystem == subsystem) found = &diagnostic;
            return found;
        };

        // 三个插件都在：各写各的缓存，登记的版本写进缓存；段按插件 id 排。
        Plugins::OwnedMemberRegistry allOwned;
        Script::ScriptSectionRegistry allSections(allOwned);
        addPlugin(allOwned, allSections, "demoa", "1.2.0");
        addPlugin(allOwned, allSections, "demob", "2.0.0");
        addPlugin(allOwned, allSections, "democ", "0.3.1");
        const std::vector<MapArchiveMember> data{{dataMember("demoa"), CacheBytes("hello-a")},
            {dataMember("demob"), CacheBytes("hello-b")}, {dataMember("democ"), CacheBytes("hello-c")}};
        const auto dataOnly = archiveWith(data);
        auto allRequest = request(*dataOnly, true);
        allRequest.sections = &allSections;
        const auto all = Script::BuildMapScript(allRequest);
        RequireBuilt(all, "three third-party plugins present");
        std::map<std::string, std::vector<std::byte>> caches;
        for (const auto& cache : all.sectionCaches)
            if (cache.bytes) caches[cache.pluginId] = *cache.bytes;
        Require(all.sectionCaches.size() == 3 && caches.size() == 3, "each present third-party plugin writes a cache");
        Require(CacheText(caches["demob"]).find("\"plugin_version\": \"2.0.0\"") != std::string::npos,
            "a packaged plugin records its manifest version, not builtin");
        const auto& text = all.generated.text;
        Require(text.find("// demoa hello-a") != std::string::npos && text.find("// demoa hello-a") < text.find("// demob hello-b")
                && text.find("// demob hello-b") < text.find("// democ hello-c"),
            "sections are written in plugin id order");

        // 只有 demob 登记（在）：demoa、democ 从缓存插回，和 demob 交错，脚本逐字节相同；只有 demob 重写缓存。
        Plugins::OwnedMemberRegistry onlyBOwned;
        Script::ScriptSectionRegistry onlyB(onlyBOwned);
        addPlugin(onlyBOwned, onlyB, "demob", "2.0.0");
        const auto absentRequest = [&](const MapArchiveSession& archive) {
            auto value = request(archive, true);
            value.sections = &onlyB;
            return value;
        };
        auto withCaches = data;
        for (const auto& [id, bytes] : caches) withCaches.push_back({cacheMember(id), bytes});
        const auto cached = archiveWith(withCaches);
        const auto replayed = Script::BuildMapScript(absentRequest(*cached));
        RequireBuilt(replayed, "absent third-party plugins replay from their caches");
        Require(replayed.generated.text == text, "replayed third-party sections keep their place byte for byte");
        Require(replayed.sectionCaches.size() == 1 && replayed.sectionCaches[0].pluginId == "demob"
                && replayed.sectionCaches[0].bytes == std::optional(caches["demob"]) && replayed.missingSectionPlugins.empty(),
            "only the registered plugin rewrites its cache");
        const auto* usedA = noted(replayed, "PLUGIN_SCRIPT_CACHE_USED", "plugin:demoa/Script.Sections");
        Require(usedA && usedA->severity == DiagnosticSeverity::Info && usedA->message.find("（2 行）") != std::string::npos
                && noted(replayed, "PLUGIN_SCRIPT_CACHE_USED", "plugin:democ/Script.Sections"),
            "each replay is noted for its plugin with the inserted line count");

        // 缓存删了：图里只剩它的数据成员，不再插回（第三方插件不在时看不出它要不要段）。
        {
            auto removed = absentRequest(*cached);
            removed.removedMapMembers = {cacheMember("demoa")};
            const auto built = Script::BuildMapScript(removed);
            Require(built.Succeeded() && built.generated.text.find("// demoa") == std::string::npos
                    && built.generated.text.find("// democ hello-c") != std::string::npos && built.missingSectionPlugins.empty(),
                "without its cache an unregistered plugin has no section");
        }
        // 它的成员改了或删了：拒绝。
        {
            auto changed = absentRequest(*cached);
            changed.editedMapMembers = {{dataMember("demoa"), CacheBytes("changed")}};
            const auto built = Script::BuildMapScript(changed);
            Require(!built.Succeeded() && noted(built, "PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED", "plugin:demoa/Script.Sections"),
                "a changed member of an unregistered plugin refuses the build");
            auto gone = absentRequest(*cached);
            gone.removedMapMembers = {dataMember("democ")};
            const auto goneBuilt = Script::BuildMapScript(gone);
            Require(!goneBuilt.Succeeded() && noted(goneBuilt, "PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED", "plugin:democ/Script.Sections"),
                "a removed member of an unregistered plugin refuses the build");
        }
        // 版本不是 主.次.修订（含 builtin）、输入不在它自己的目录下、输入是缓存本身：拒绝。
        const auto parsedA = Script::ParseScriptSectionCache(caches["demoa"], "demoa");
        Require(parsedA.Succeeded() && parsedA.value && parsedA.value->pluginVersion == "1.2.0" && parsedA.value->sections.size() == 1,
            "the demoa cache parses with its version");
        const auto refusedA = [&](const Script::ScriptSectionCache& cache, std::string_view what) {
            const auto bytes = Script::SerializeScriptSectionCache(cache);
            Require(bytes.Succeeded() && bytes.value, ("serialize demoa cache: " + std::string(what)).c_str());
            auto members = data;
            members.push_back({cacheMember("demoa"), *bytes.value});
            const auto archive = archiveWith(members);
            const auto built = Script::BuildMapScript(absentRequest(*archive));
            Require(!built.Succeeded() && noted(built, "PLUGIN_SCRIPT_CACHE_INVALID", "plugin:demoa/Script.Sections"),
                ("refused: " + std::string(what)).c_str());
        };
        {
            auto builtin = *parsedA.value;
            builtin.pluginVersion = std::string(Script::kBuiltinPluginVersion);
            refusedA(builtin, "an unregistered plugin claiming the builtin version");
            auto loose = *parsedA.value;
            loose.pluginVersion = "1.2";
            refusedA(loose, "a version that is not major.minor.patch");
            auto foreign = *parsedA.value;
            foreign.sections.front().inputs[dataMember("demob")] = std::string(64, 'a');
            refusedA(foreign, "an input in another plugin's folder");
            auto legacy = *parsedA.value;
            legacy.sections.front().inputs["audastra\\warvk.ini"] = std::string(64, 'a');
            refusedA(legacy, "a legacy path an unregistered plugin cannot own");
            auto self = *parsedA.value;
            self.sections.front().inputs[cacheMember("demoa")] = std::string(64, 'a');
            refusedA(self, "a section that depends on its own cache");
            auto command = *parsedA.value;
            command.sections.front().anchors[static_cast<std::size_t>(Script::ScriptAnchor::MainEnd)] += "    #include \"own.j\"\n";
            refusedA(command, "a cached section with a preprocessor command");
        }
    }
}
