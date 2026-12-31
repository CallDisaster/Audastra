#include "War3MapCore/Services/MapTestService.h"
#include "War3MapCore/Services/MapTestWorkspace.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Text/SlkCells.h"
#include "../MapDataFixtures.h"
#include "../support/PlacedArchive.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>

// 原生 SLK 测试优化的真实游戏数据门禁：用本机原版 MPQ 的物编表生成测试副本，
// 不需要 YDWE、Lua 或 w3x2lni。未设置游戏目录时跳过（返回 77）。
namespace {
using namespace War3Map;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::vector<std::byte> Bytes(std::string_view text) { return {reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size())}; }
std::string AsText(const std::vector<std::byte>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
template<class T> bool HasCode(const T& result, std::string_view code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [&](const auto& diagnostic) { return diagnostic.code == code; });
}
template<class T> void Success(const T& result, const char* message) {
    if (result.Succeeded()) return;
    std::string text(message); for (const auto& d : result.diagnostics) text += "\n" + d.code + ": " + d.message;
    throw std::runtime_error(text);
}
// 节内某键的原始值；无此节或键返回空。
std::optional<std::string> ProfileValue(std::string_view text, std::string_view id, std::string_view key) {
    bool section = false;
    for (std::size_t start = 0; start < text.size();) {
        auto end = text.find('\n', start); if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(start, end - start); if (line.ends_with('\r')) line.remove_suffix(1);
        start = end + 1;
        if (line.starts_with('[')) { section = line.starts_with("[" + std::string(id) + "]"); continue; } // 原版有的节名后面还有空白
        if (section && line.starts_with(std::string(key) + "=")) return std::string(line.substr(key.size() + 1));
    }
    return std::nullopt;
}
bool SlkHasRow(std::string_view text, std::string_view id) {
    return text.find(";K\"" + std::string(id) + "\"") != std::string_view::npos;
}
// 表里某一行某一列的值；没有这一行这一列返回空。
std::string SlkCell(std::string_view text, std::string_view id, std::string_view column) {
    const auto cells = Text::ParseSlkCells(text, Text::SlkCellMode::CatalogStrict);
    Require(cells.Succeeded() && cells.value->contains(1), "the table is readable");
    const auto head = std::ranges::find(cells.value->at(1), column, &std::pair<const int, std::string>::second);
    if (head == cells.value->at(1).end()) return {};
    for (const auto& [number, row] : *cells.value)
        if (const auto name = row.find(1); name != row.end() && name->second == id)
            if (const auto cell = row.find(head->first); cell != row.end()) return cell->second;
    return {};
}
struct Temp {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("forge-test-slk-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    Temp() { Require(std::filesystem::create_directory(root), "fresh owned SLK fixture root"); }
    ~Temp() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
};
std::filesystem::path EnvironmentPath(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    Require(size <= 32768, "environment path exceeds supported Windows budget");
    std::wstring value(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
    Require(written != 0 && written < size, "environment changed during bounded read");
    value.resize(written);
    return std::filesystem::path(value);
}
template<class Document, class Value> void Add(Document& document, ObjectData::ObjectType type, const char* id,
    const ObjectData::ModificationKey& key, ObjectData::NativeValueType valueType, Value value) {
    Require(document.AddModification({type, id}, key, valueType, std::move(value)).Succeeded(), key.fieldId.c_str());
}
}

int main(int argc, char** argv) {
    try {
        std::filesystem::path game = argc == 2 ? std::filesystem::absolute(argv[1]) : EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
        if (game.empty()) { std::cout << "No game root configured (FORGE_WORLD_GAME_ROOT); native SLK game-data gate not executed\n"; return 77; }
        Temp temp;
        using ObjectData::ObjectType; using ObjectData::NativeValueType;
        auto units = ObjectData::NativeObjectDocument::CreateEmpty(ObjectType::Unit); Success(units, "create unit fixture");
        Require(units.value->AddCustomObject("H001", "hfoo").Succeeded(), "custom unit");
        Add(*units.value, ObjectType::Unit, "H001", {"uhpm"}, NativeValueType::Int32, std::int32_t{1234});
        Add(*units.value, ObjectType::Unit, "H001", {"unam"}, NativeValueType::String, std::string("TRIGSTR_046"));
        Add(*units.value, ObjectType::Unit, "H001", {"utub"}, NativeValueType::String, std::string("Strong, fast"));
        Require(units.value->AddCustomObject("E001", "Ecen").Succeeded(), "custom hero");
        Add(*units.value, ObjectType::Unit, "E001", {"utub"}, NativeValueType::String, std::string{});
        // 作者对原版物体的修改直接改表格里它自己的那一行。
        Require(units.value->AddOriginalObject("hfoo").Succeeded(), "original unit override");
        Add(*units.value, ObjectType::Unit, "hfoo", {"uhpm"}, NativeValueType::Int32, std::int32_t{777});
        Add(*units.value, ObjectType::Unit, "hfoo", {"unam"}, NativeValueType::String, std::string("TRIGSTR_043"));
        Add(*units.value, ObjectType::Unit, "hfoo", {"utub"}, NativeValueType::String, std::string("TRIGSTR_045"));
        const auto unitBytes = ObjectData::NativeObjectCodec(ObjectType::Unit).Serialize(*units.value); Success(unitBytes, "encode units");

        auto destructables = ObjectData::NativeObjectDocument::CreateEmpty(ObjectType::Destructable); Success(destructables, "create destructable fixture");
        Require(destructables.value->AddCustomObject("D001", "ATg1").Succeeded(), "custom destructable");
        Add(*destructables.value, ObjectType::Destructable, "D001", {"bmas"}, NativeValueType::Unreal, 1.23456789f);
        const auto destructableBytes = ObjectData::NativeObjectCodec(ObjectType::Destructable).Serialize(*destructables.value); Success(destructableBytes, "encode destructables");

        auto abilities = ObjectData::NativeObjectDocument::CreateEmpty(ObjectType::Ability); Success(abilities, "create ability fixture");
        Require(abilities.value->AddCustomObject("A000", "AHbz").Succeeded(), "custom ability");
        Add(*abilities.value, ObjectType::Ability, "A000", {"Hbz2", 2, 2}, NativeValueType::Unreal, 12.5f);
        const auto abilityBytes = ObjectData::NativeObjectCodec(ObjectType::Ability).Serialize(*abilities.value); Success(abilityBytes, "encode abilities");

        auto settings = MapDataFixtures::FullMapSettingsV25();
        const std::vector<MapArchiveMember> members{{"war3map.w3i", settings.bytes}, {"war3map.w3u", *unitBytes.value},
            {"war3map.w3b", *destructableBytes.value}, {"war3map.w3a", *abilityBytes.value},
            {"war3map.j", Bytes("// unchanged source JASS\ncall F(\"TRIGSTR_043\")\n")}, {"war3map.wts", Bytes("STRING 42\r\n{\r\nName of the map\r\n}\r\nSTRING 46\r\n{\r\nFixture Footman\r\n}\r\n"
                "STRING 43\r\n{\r\nAlso in the script\r\n}\r\nSTRING 44\r\n{\r\nNobody knows\r\n}\r\nSTRING 45\r\n{\r\nTip\r\n}\r\n")},
            {"tiara.ai", Bytes("opaque-ai-byte-fixture")}, {"war3map.wtg", Bytes("opaque-author-trigger-byte-fixture")},
            {"opaque/resource.bin", {std::byte{19}, std::byte{0}, std::byte{99}}}};
        const auto source = WriteVerifiedArchive(temp.root / "source.w3x", members); Success(source, "write original map fixture");

        // 与编辑器、命令行相同：测试任务目录先加清理租约，再在其下的 prepared 里准备；SLK 产物不能直接在锁住的目录里保存。
        const auto run = temp.root / "run";
        Require(std::filesystem::create_directory(run), "create test run directory");
        auto runLease = Services::FreezeMapTestWorkspace(run); Success(runLease, "lock the test run directory like the editor does");
        Services::MapTestRequest request;
        request.inputMap = source.value->path; request.expectedInputSha256 = source.value->sha256; request.sourceMap = source.value->path;
        request.gameRoot = game; request.workspace = run / "prepared"; request.optimizeSlk = true;
        const auto optimized = Services::PrepareMapTest(request, Script::OptimizeMapTestSlk);
        Success(optimized, "native SLK conversion with real game tables");
        Require(HasCode(optimized, "MAP_TEST_SLK_SUMMARY"), "conversion summary reaches the caller");
        Require(optimized.value->optimizedSlk && optimized.value->testMap != source.value->path, "SLK only writes the independent artifact");
        Require(!std::filesystem::exists(request.workspace / "slk-test.lua"), "no external Lua runner is written");

        const auto final = MapArchiveSession::Open(optimized.value->testMap); Success(final, "open optimized test archive");
        const auto unitData = final.value->ReadMember("Units\\UnitData.slk"); Success(unitData, "read generated unit table");
        Require(SlkHasRow(AsText(*unitData.value), "H001") && SlkHasRow(AsText(*unitData.value), "E001"), "custom units become table rows");
        const auto unitBalance = final.value->ReadMember("Units\\UnitBalance.slk"); Success(unitBalance, "read generated balance table");
        Require(AsText(*unitBalance.value).find("K1234") != std::string::npos, "custom hit points written into the balance row");
        const auto unitProfile = final.value->ReadMember("Units\\CampaignUnitStrings.txt"); Success(unitProfile, "read generated unit profile");
        const auto profile = AsText(*unitProfile.value);
        Require(ProfileValue(profile, "H001", "Name") == std::optional<std::string>("Fixture Footman"), "TRIGSTR name resolved into profile");
        Require(ProfileValue(profile, "H001", "Ubertip") == std::optional<std::string>("\"Strong, fast\""), "comma text quoted as one item");
        Require(final.value->HasMember("Units\\DestructableData.slk"), "destructable table generated");
        const auto destructableData = final.value->ReadMember("Units\\DestructableData.slk"); Success(destructableData, "read destructable table");
        Require(SlkHasRow(AsText(*destructableData.value), "D001"), "custom destructable becomes a table row");
        const auto abilityData = final.value->ReadMember("Units\\AbilityData.slk"); Success(abilityData, "read ability table");
        Require(SlkHasRow(AsText(*abilityData.value), "A000"), "custom ability becomes a table row");

        // 单位物编里一个也不剩：游戏载入时不用再逐个去查修改。
        const auto residualBytes = final.value->ReadMember("war3map.w3u"); Success(residualBytes, "read residual unit object data");
        const auto residual = ObjectData::NativeObjectCodec(ObjectType::Unit).Parse(*residualBytes.value);
        Require(residual.Succeeded(), "residual unit object data parses");
        const auto* residualDocument = dynamic_cast<const ObjectData::NativeObjectDocument*>(residual.document.get());
        Require(residualDocument != nullptr, "residual document type");
        Require(residualDocument->Objects().empty(), "custom units, an emptied tooltip and a changed stock unit all leave the object file");
        Require(ProfileValue(profile, "E001", "Ubertip") == std::optional<std::string>("\"\""), "the tooltip the author emptied stays empty");
        const auto humanProfile = final.value->ReadMember("Units\\HumanUnitStrings.txt"); Success(humanProfile, "read the stock unit's own text file");
        const auto stockUnit = ProfileValue(AsText(*humanProfile.value), "hfoo", "Name").value_or("?") + "|" + ProfileValue(AsText(*humanProfile.value), "hfoo", "Ubertip").value_or("?")
            + "|" + ProfileValue(profile, "hfoo", "Name").value_or("?") + "|" + SlkCell(AsText(*unitBalance.value), "hfoo", "HP");
        Require(stockUnit == "Also in the script|Tip|?|777", ("a changed stock unit is changed where it stands, its texts are written out: " + stockUnit).c_str());
        // 地图信息里用着的 42、脚本里也用着的 43 留着；只给物编用的 46 和 45、没有地方用的 44 去掉了。
        const auto strings = final.value->ReadMember("war3map.wts"); Success(strings, "read the string table");
        Require(AsText(*strings.value) == "STRING 42\r\n{\r\nName of the map\r\n}\r\n\r\nSTRING 43\r\n{\r\nAlso in the script\r\n}\r\n\r\n",
            "the string table keeps what is still used");

        for (const auto& member : members) {
            if ((member.name.starts_with("war3map.w3") && member.name != "war3map.w3i") || member.name == "war3map.wts") continue;
            const auto bytes = final.value->ReadMember(member.name); Success(bytes, "unrelated member retained");
            Require(*bytes.value == member.data, "JASS, WTG, imports and opaque runtime bytes preserved");
        }
        Require(*Sha256File(source.value->path).value == source.value->sha256, "source map byte identity retained");

        // 原版的数值分两套，对战的地图和自定义地图各用各的：写进测试副本的表也要是这张图用的那一套。
        auto mounted = Game::GameDataSource::MountStrict(game); Success(mounted, "mount the game");
        const auto stock = [&](const char* path) {
            const auto bytes = mounted.value->ReadFile(path); Success(bytes, "read a table of the game");
            return SlkCell(AsText(*bytes.value), "hkni", "HP");
        };
        const std::string balance = "Units\\UnitBalance.slk", customBalance = "Custom_V1\\Units\\UnitBalance.slk";
        Require(!stock(balance.c_str()).empty() && !stock(customBalance.c_str()).empty() && stock(balance.c_str()) != stock(customBalance.c_str()),
            "the game keeps two sets of values");
        for (const std::int32_t set : {1, 2}) {
            Temp setTemp;
            auto chosen = MapData::MapSettings::Parse(settings.bytes); Success(chosen, "read the settings fixture");
            chosen.value->gameDataSet = set;
            const auto w3i = chosen.value->Serialize(); Success(w3i, "write the settings of the map");
            auto setMembers = members; setMembers.front().data = *w3i.value;
            const auto map = WriteVerifiedArchive(setTemp.root / "source.w3x", setMembers); Success(map, "write the map");
            Services::MapTestSlkRequest written{map.value->path, map.value->path.parent_path() / "tables.w3x", game,
                map.value->path.parent_path(), map.value->sha256};
            Success(Script::OptimizeMapTestSlk(written), "write the tables");
            const auto result = MapArchiveSession::Open(written.outputMap); Success(result, "open the result");
            const auto table = result.value->ReadMember(balance); Success(table, "read the written table");
            Require(SlkCell(AsText(*table.value), "hkni", "HP") == stock(set == 1 ? customBalance.c_str() : balance.c_str()),
                "the written tables hold the values this map uses");
        }

        // 脚本自己拼编号的地图：说不准会用到哪几条，字符串表原样留着。
        {
            Temp computedTemp;
            auto computed = members; computed[4].data = Bytes("call F(\"TRIGSTR_\" + I2S(i))\n");
            const auto map = WriteVerifiedArchive(computedTemp.root / "source.w3x", computed); Success(map, "write the map that computes its references");
            Services::MapTestSlkRequest written{map.value->path, map.value->path.parent_path() / "tables.w3x", game, map.value->path.parent_path(), map.value->sha256};
            Success(Script::OptimizeMapTestSlk(written), "write the tables");
            const auto result = MapArchiveSession::Open(written.outputMap); Success(result, "open the result");
            const auto table = result.value->ReadMember("war3map.wts"); Success(table, "read the string table");
            Require(computed[5].name == "war3map.wts" && *table.value == computed[5].data, "the string table is left alone");
        }

        // 有的文件认不出名字：里面用没用到 44 看不出来，留着；只给物编用的照样去掉。
        {
            Temp namelessTemp;
            std::vector<PlacedArchive::Placed> files;
            std::string listed;
            for (const auto& member : members) {
                files.push_back({member.name, member.data});
                if (member.name != "opaque/resource.bin") listed += member.name + "\r\n";
            }
            files.push_back({"(listfile)", Bytes(listed)}); files.push_back({"#hash", {}}); files.push_back({"#blocks", {}});
            const auto map = PlacedArchive::PlaceArchive(namelessTemp.root / "source.w3x", files, 256);
            Services::MapTestSlkRequest written{map, map.parent_path() / "tables.w3x", game, map.parent_path(), *Sha256File(map).value};
            const auto made = Script::OptimizeMapTestSlk(written); Success(made, "write the tables");
            const auto result = MapArchiveSession::Open(written.outputMap); Success(result, "open the result");
            Require(result.value->OpaqueMemberCount() == 1, "the file without a name is still there");
            const auto table = result.value->ReadMember("war3map.wts"); Success(table, "read the string table");
            const auto text = AsText(*table.value);
            Require(text.find("STRING 44\r\n") != std::string::npos && text.find("STRING 45\r\n") == std::string::npos, "a string nobody is seen using stays");
            Require(std::ranges::any_of(made.diagnostics, [](const auto& note) { return note.message.find("说不准用没用到的 1 条") != std::string::npos; }), "the note says so");

            // 这样的图文件表不能加大。改过的原版物体散在许多说明文件里，放不下就留在物编文件里，自定义物体照样搬。
            const auto renamed = [](ObjectType type, const std::vector<std::byte>& bytes, const ObjectData::ModificationKey& name, std::initializer_list<const char*> ids) {
                auto parsed = ObjectData::NativeObjectCodec(type).Parse(bytes);
                auto* document = dynamic_cast<ObjectData::NativeObjectDocument*>(parsed.document.get());
                Require(document != nullptr, "read the object file again");
                for (const auto* id : ids) {
                    Require(document->AddOriginalObject(id).Succeeded(), id);
                    Add(*document, type, id, name, NativeValueType::String, std::string("Renamed"));
                }
                return *ObjectData::NativeObjectCodec(type).Serialize(*document).value;
            };
            auto crowded = files;
            for (auto& file : crowded) {
                if (file.name == "war3map.w3u") file.data = renamed(ObjectType::Unit, *unitBytes.value, {"unam"}, {"ogru", "ugho", "earc", "nban"});
                if (file.name == "war3map.w3a") file.data = renamed(ObjectType::Ability, *abilityBytes.value, {"anam", 0, 0}, {"AHbz", "AOww", "AUan", "AEmb", "ANrf"});
                if (file.name == "(listfile)") file.data = Bytes(listed + "war3map.w3q\r\n");
            }
            const auto noUpgrades = ObjectData::NativeObjectCodec(ObjectType::Upgrade).Serialize(*ObjectData::NativeObjectDocument::CreateEmpty(ObjectType::Upgrade).value);
            crowded.insert(crowded.begin(), {"war3map.w3q", renamed(ObjectType::Upgrade, *noUpgrades.value, {"gnam", 1, 0}, {"Rhme", "Rome", "Rume", "Resm"})});
            const auto full = PlacedArchive::PlaceArchive(namelessTemp.root / "crowded.w3x", crowded, 32);
            Services::MapTestSlkRequest squeezed{full, full.parent_path() / "squeezed.w3x", game, full.parent_path(), *Sha256File(full).value};
            const auto fitted = Script::OptimizeMapTestSlk(squeezed); Success(fitted, "write what fits into the file table");
            Require(std::ranges::any_of(fitted.diagnostics, [](const auto& note) { return note.message.find("文件表快满了") != std::string::npos; }), "the note names the full file table");
            const auto squeezedMap = MapArchiveSession::Open(squeezed.outputMap); Success(squeezedMap, "open the squeezed result");
            const auto smallUnits = squeezedMap.value->ReadMember("war3map.w3u"); Success(smallUnits, "read its unit file");
            const auto left = ObjectData::NativeObjectCodec(ObjectType::Unit).Parse(*smallUnits.value);
            const auto* document = dynamic_cast<const ObjectData::NativeObjectDocument*>(left.document.get());
            Require(document && document->FindObject({ObjectType::Unit, "ogru"}) && !document->FindObject({ObjectType::Unit, "H001"})
                && !squeezedMap.value->HasMember("Units\\OrcUnitStrings.txt"), "custom units are moved, changed stock units stay");
        }

        // 拒绝路径：缺游戏目录、地图含 LNI 物编。均不写出地图。
        const auto workspace = source.value->path.parent_path();
        Require(std::filesystem::equivalent(workspace, temp.root), "rejection fixture stays in the owned temporary directory");
        Services::MapTestSlkRequest rejected{source.value->path, workspace / "rejected.w3x", {}, workspace, source.value->sha256};
        Require(HasCode(Script::OptimizeMapTestSlk(rejected), "MAP_TEST_SLK_GAME"), "missing game root fails before reading tables");
        Require(!std::filesystem::exists(rejected.outputMap), "rejected run writes no map");

        Temp lniTemp;
        auto lniMembers = members; lniMembers.push_back({"table\\unit.ini", Bytes("[H001]\nHP = 1\n")});
        const auto lniSource = WriteVerifiedArchive(lniTemp.root / "source.w3x", lniMembers); Success(lniSource, "write LNI fixture");
        const auto lniWorkspace = lniSource.value->path.parent_path();
        Services::MapTestSlkRequest lni{lniSource.value->path, lniWorkspace / "lni.w3x", game, lniWorkspace, lniSource.value->sha256};
        Require(HasCode(Script::OptimizeMapTestSlk(lni), "SLK_LNI_UNSUPPORTED"), "LNI object data is rejected rather than ignored");
        Require(!std::filesystem::exists(lni.outputMap), "LNI rejection writes no map");

        // 可选真实地图门禁：只读源图，输出写进本次临时目录；打印转换摘要。
        if (const auto realMap = EnvironmentPath(L"FORGE_SLK_REAL_MAP"); !realMap.empty()) {
            const auto realSha = Sha256File(realMap); Success(realSha, "hash real map");
            Temp realTemp;
            Services::MapTestRequest real;
            real.inputMap = realMap; real.expectedInputSha256 = *realSha.value; real.sourceMap = realMap;
            real.gameRoot = game; real.workspace = realTemp.root / "prepared"; real.optimizeSlk = true;
            const auto started = GetTickCount64();
            const auto prepared = Services::PrepareMapTest(real, Script::OptimizeMapTestSlk);
            for (const auto& diagnostic : prepared.diagnostics) std::cout << diagnostic.code << ": " << diagnostic.message << '\n';
            Success(prepared, "native SLK on the configured real map");
            Require(*Sha256File(realMap).value == *realSha.value, "real source map unchanged");
            std::cout << "Real map SLK in " << (GetTickCount64() - started) << " ms\n";
        }
        std::cout << "Native SLK game-data gate passed; no YDWE, Lua or w3x2lni used\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
