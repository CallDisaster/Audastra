#include "War3MapCore/Services/ArchiveMemberEdit.h"
#include "War3MapCore/Services/ResourceUsages.h"

#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace War3Map;
using namespace War3Map::Services;

void Expect(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

constexpr const char* kModel = "war3mapImported\\Hero.mdx";

void TestPathForms() {
    const ResourcePathMatcher model(kModel);
    const auto count = [&](std::string_view text) { return model.Count(ResourcePathMatcher::Normalize(text)); };
    Expect(count("call AddSpecialEffect(\"war3mapImported\\\\Hero.mdl\", 0, 0)") == 1, "script spelling, .mdl for .mdx");
    Expect(count("WAR3MAPIMPORTED/hero.MDX and war3mapImported\\Hero.mdx") == 2, "case and slash direction do not matter");
    Expect(count("Other\\war3mapImported\\Hero.mdx") == 0, "a longer path is another file");
    Expect(count("war3mapImported\\Hero.mdx2") == 0 && count("war3mapImported\\Hero2") == 0 && count("war3mapImported\\Hero\\Skin.blp") == 0,
        "the whole name has to be there");
    Expect(count("K\"war3mapImported\\Hero\"") == 1 && ResourcePathMatcher("Hero.mdx").Count("hero = \"hero\"") == 0,
        "tables leave the extension out, a bare word is not a path");

    const auto value = [](const ResourcePathMatcher& path, std::string_view text) { return path.IsValue(ResourcePathMatcher::Normalize(text)); };
    Expect(value(model, "war3mapImported\\Hero") && value(model, "war3mapImported/Hero.mdl"), "fields may leave the extension out");
    Expect(value(model, "Units\\Foo.mdl, war3mapImported\\Hero.mdl"), "one entry of a comma list");
    Expect(!value(model, "war3mapImported\\Hero2") && !value(model, "Hero.mdx") && !value(model, ""), "other values");
    const ResourcePathMatcher icon("Icons\\A.blp"), reforged("Textures\\A.dds");
    Expect(value(icon, "Icons\\A.tga") && icon.Count(ResourcePathMatcher::Normalize("Icons/A.TGA Icons\\A.blp")) == 2, "the game reads the .blp for a .tga");
    Expect(!value(icon, "Icons\\A.dds") && value(reforged, "Textures\\A.tif") && value(reforged, "Textures\\A"), "newer maps read the .dds for the others");
    Expect(!value(ResourcePathMatcher("Sound\\A.wav"), "Sound\\A"), "sounds always carry their extension");
    Expect(!value(ResourcePathMatcher("Hero.mdx"), "Hero") && value(ResourcePathMatcher("Hero.mdx"), "Hero.mdl"), "a bare word is not a path");
}

void TestCompanions() {
    const auto icon = FindResourceCompanion("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNHero.blp");
    Expect(icon && icon->name == "BTNHero.blp", "disabled icon follows its button icon");
    const auto value = [&](std::string_view text) { return icon->matcher.IsValue(ResourcePathMatcher::Normalize(text)); };
    Expect(value("ReplaceableTextures\\CommandButtons\\BTNHero.blp") && value("war3mapImported\\BTNHero"), "in whatever folder the icon lies");
    Expect(!value("ReplaceableTextures\\CommandButtons\\BTNHero2.blp"), "another icon");
    const auto count = [&](std::string_view text) { return icon->matcher.Count(ResourcePathMatcher::Normalize(text)); };
    Expect(count("call SetIcon(\"ReplaceableTextures\\\\CommandButtons\\\\BTNHero.blp\", 'A000')") == 1 && count("Art=war3mapImported/BTNHero") == 1,
        "code writes the folder in front of the name");
    Expect(count("CommandButtonsDisabled\\DISBTNHero.blp") == 0 && count("btnhero = 1") == 0, "the disabled icon itself, a variable");
    const auto portrait = FindResourceCompanion("Units\\Hero_Portrait.mdx");
    Expect(portrait && portrait->name == "Units\\Hero.mdx" && portrait->matcher.IsValue("units\\hero.mdl"), "portrait follows its model");
    Expect(!FindResourceCompanion("war3mapImported\\BTNHero.blp") && !FindResourceCompanion(kModel) && !FindResourceCompanion("_Portrait.mdx"),
        "everything else is found by its own path");
}

// 装饰物有几种变化时，物编里写的是不带编号的模型，读的是带编号的文件。
void TestVariations() {
    const auto splits = [](std::string_view path) {
        std::string text;
        for (const auto& variation : FindResourceVariations(path)) {
            text += std::to_string(variation.number);
            for (const auto* model : {"doodads\\tree", "doodads\\tree1", "doodads\\tree12"}) if (variation.matcher.IsValue(model)) text += std::string(":") + model + ' ';
        }
        return text;
    };
    Expect(splits("Doodads\\Tree2.mdx") == "2:doodads\\tree ", "one digit");
    Expect(splits("Doodads\\Tree12.mdl") == "2:doodads\\tree1 12:doodads\\tree ", "digits may belong to either part");
    Expect(splits("Doodads\\Tree01.mdx") == "1", "numbers have no leading zero");
    Expect(splits("Doodads\\Tree.mdx").empty() && splits("Doodads\\Tree2.blp").empty() && splits("Doodads\\2.mdx").empty(), "nothing to split");

    const auto object = [](ObjectData::ObjectType type, const char* id, const char* field, std::string value, const char* counted = nullptr, std::int32_t count = 0) {
        ObjectData::ObjectRecord record;
        record.key = {type, id};
        ObjectData::ObjectModification model;
        model.key.fieldId = field;
        model.value = std::move(value);
        record.modifications.push_back(model);
        if (counted) {
            ObjectData::ObjectModification variations;
            variations.key.fieldId = counted;
            variations.value = count;
            record.modifications.push_back(variations);
        }
        return record;
    };
    const std::vector doodads{object(ObjectData::ObjectType::Doodad, "D000", "dfil", "Doodads\\Tree", "dvar", 3),
        object(ObjectData::ObjectType::Doodad, "D001", "file", "Doodads\\Tree.mdl", "numVar", 1), // 只有一种变化，读的是不带编号的
        object(ObjectData::ObjectType::Doodad, "D002", "dfil", "Doodads\\Tree.mdl")};             // 照基础物体，不知道是几种
    const std::vector gates{object(ObjectData::ObjectType::Destructable, "B000", "bfil", "Doodads/Tree", "bvar", 10)};
    const std::vector units{object(ObjectData::ObjectType::Unit, "h000", "umdl", "Doodads\\Tree.mdl")}; // 单位没有变化
    std::vector<ProjectSearchObjectSource> objects(3);
    objects[0].type = ObjectData::ObjectType::Doodad; objects[0].records = doodads;
    objects[1].type = ObjectData::ObjectType::Destructable; objects[1].records = gates;
    objects[2].type = ObjectData::ObjectType::Unit; objects[2].records = units;
    const auto users = [&](std::string_view path) {
        std::string text;
        for (const auto& usage : FindResourceUsages({nullptr, objects, nullptr}, ResourcePathMatcher(path), FindResourceVariations(path)))
            text += usage.owner + '/' + usage.detail + ' ';
        return text;
    };
    Expect(users("Doodads\\Tree2.mdx") == "D000/dfil D002/dfil B000/bfil ", "third variation: " + users("Doodads\\Tree2.mdx"));
    Expect(users("Doodads\\Tree3.mdx") == "D002/dfil B000/bfil ", "D000 has only three: " + users("Doodads\\Tree3.mdx"));
    Expect(users("Doodads\\Tree12.mdx") == "D002/dfil ", "nobody counts that far: " + users("Doodads\\Tree12.mdx"));
    Expect(users("Doodads\\Tree.mdx") == "D000/dfil D001/file D002/dfil B000/bfil h000/umdl ", "the model itself: " + users("Doodads\\Tree.mdx"));
    Expect(users("Doodads\\Bush2.mdx").empty(), "another model");
}

// Lua 文件按模块名加载，不写扩展名，文件夹之间写点。
void TestLuaModules() {
    const auto count = [](std::string_view path, std::string_view text) {
        return ResourcePathMatcher(path).Count(ResourcePathMatcher::Normalize(text));
    };
    constexpr std::string_view kLog = "scripts\\util\\Log.lua";
    for (const std::string_view text : {"local log = require \"scripts.util.log\"", "require('scripts/util/log')", "require ( 'util.log' )",
             "pcall(require, \"log\")", "local names = {\"util.log\", \"util.math\"}", "dofile(\"scripts\\\\util\\\\log.lua\")",
             "call Cheat(\"exec-lua: \\\"scripts.util.log\\\"\")", "call Cheat(\"exec-lua:scripts.util.log\")", "exec-lua: \"util.log\"", "exec-lua:util.log"})
        Expect(count(kLog, text) == 1, "loads the module once: " + std::string(text));
    for (const std::string_view text : {"print(\"log\")", "prerequire \"log\"", "require \"blog\"", "require \"other.log\"", "require \"util\"",
             "require \"util.log.lua\"", "require(log)", "call Cheat(\"exec-lua: \\\"main\\\"\")", "-- util.log"})
        Expect(count(kLog, text) == 0, "does not load the module: " + std::string(text));
    Expect(count("scripts\\ac\\init.lua", "require 'ac' require 'ac.init'") == 2, "a folder loads its init.lua");
    Expect(count("main.lua", "call Cheat(\"exec-lua: \\\"main\\\"\") -- main") == 1, "the entry module");
    Expect(count("war3mapImported\\util.mdx", "require 'util'") == 0, "only Lua files are modules");
}

// 删除前的查找：没有人直接写的文件，按游戏跟着找的那个文件查，via 写明是哪个。
void TestMentions() {
    const auto member = [](const char* name, const std::string& text) {
        const auto* data = reinterpret_cast<const std::byte*>(text.data());
        return MapArchiveMember{name, std::vector<std::byte>(data, data + text.size())};
    };
    const std::vector members{member("war3map.w3d", std::string("Doodads\\Rock.mdl") + '\0'), member("war3map.w3u", std::string("Doodads\\Rock.mdl") + '\0'),
        member("war3map.w3a", std::string("Units\\Hero") + '\0'), member("war3map.j", "call SetIcon(\"ReplaceableTextures\\\\CommandButtons\\\\BTNHero.blp\")")};
    const std::vector<std::string> targets{"Doodads\\Rock1.mdx", "Doodads\\Rock.mdx", "Units\\Hero_Portrait.mdx",
        "ReplaceableTextures\\CommandButtonsDisabled\\DISBTNHero.blp", "Units\\Other_Portrait.mdx"};
    std::string text;
    for (const auto& mentions : FindArchivePathMentions(members, targets)) {
        for (const auto& mention : mentions) text += mention.member + '<' + mention.via + '*' + std::to_string(mention.count) + ' ';
        text += '\n';
    }
    Expect(text ==
        "war3map.w3d<Doodads\\Rock.mdx*1 \n" // 单位没有变化，写着 Rock.mdl 也不是在用 Rock1.mdx
        "war3map.w3d<*1 war3map.w3u<*1 \n"
        "war3map.w3a<Units\\Hero.mdx*1 \n"
        "war3map.j<BTNHero.blp*1 \n"
        "\n", "mentions before removing:\n" + text);
}

std::uint32_t AddArgument(Trigger::TriggerDocument& document, std::string value) {
    Trigger::ArgumentNode argument;
    argument.type = 3;
    argument.value.text = std::move(value);
    document.argumentNodes.push_back(std::move(argument));
    return static_cast<std::uint32_t>(document.argumentNodes.size() - 1);
}

std::uint32_t AddAction(Trigger::TriggerDocument& document, std::vector<std::uint32_t> arguments, bool enabled = true) {
    Trigger::EcaNode eca;
    eca.type = 2;
    eca.name.text = "AddSpecialEffectLocBJ";
    eca.enabled = enabled ? 1 : 0;
    eca.arguments = std::move(arguments);
    document.ecaNodes.push_back(std::move(eca));
    return static_cast<std::uint32_t>(document.ecaNodes.size() - 1);
}

Trigger::TriggerDocument MakeTriggers() {
    Trigger::TriggerDocument document;
    Trigger::TriggerRecord setup;
    setup.id = 7;
    setup.name.text = "Setup";
    // 同一条语句写了两次只算一处；第二条禁用；第三条写在字符串表里；第四条用的是别的模型。
    setup.ecas = {AddAction(document, {AddArgument(document, kModel), AddArgument(document, "war3mapImported\\Hero.mdl")}),
        AddAction(document, {AddArgument(document, "war3mapImported\\Hero")}, false),
        AddAction(document, {AddArgument(document, "TRIGSTR_005")}),
        AddAction(document, {AddArgument(document, "Units\\Foo.mdx")})};
    document.triggers.push_back(setup);
    Trigger::TriggerRecord code;
    code.id = 8;
    code.name.text = "Code";
    code.customTextFlag = 1;
    code.customText.text = "function A takes nothing returns nothing\r\n    // 说明\r\n    call Preload(\"war3mapImported\\\\Hero.mdx\")\r\nendfunction\r\n";
    document.triggers.push_back(code);
    document.wct.customCode.text = "globals\nstring s = \"WAR3MAPIMPORTED\\\\HERO.MDX\"\nendglobals\n";
    Trigger::VariableRecord path;
    path.name.text = "HeroModel";
    path.hasDefault = 1;
    path.value.text = kModel;
    document.variables.push_back(path);
    return document;
}

void TestPlaces() {
    const auto triggers = MakeTriggers();
    // 单位：自己的模型字段，每级一张图标的技能；还有一个原版单位只在外观文件里改了模型。
    ObjectData::ObjectRecord hero;
    hero.key = {ObjectData::ObjectType::Unit, "h000"};
    hero.parentRawcode = "hfoo";
    ObjectData::ObjectModification model;
    model.key.fieldId = "umdl";
    model.value = std::string("war3mapImported\\Hero.mdl");
    hero.modifications.push_back(model);
    std::vector<std::byte> empty(12);
    empty[0] = std::byte{3};
    auto parsed = ObjectData::NativeObjectCodec(ObjectData::ObjectType::Unit).Parse(empty);
    auto* skin = dynamic_cast<ObjectData::NativeObjectDocument*>(parsed.document.get());
    Expect(skin && skin->AddOriginalObject("hkni").Succeeded(), "synthetic skin file");
    Expect(skin->AddModification({ObjectData::ObjectType::Unit, "hkni"}, {"umdl"}, ObjectData::NativeValueType::String, std::string(kModel)).Succeeded(), "skin field");
    const auto bytes = ObjectData::NativeObjectCodec(ObjectData::ObjectType::Unit).Serialize(*skin);
    Expect(bytes.Succeeded(), "skin file serializes");
    const auto appearance = ObjectData::SkinFieldOverlay::Create(ObjectData::ObjectType::Unit, *bytes.value, {});
    Expect(appearance.Succeeded(), "skin file is read back");
    ObjectData::ObjectRecord spell;
    spell.key = {ObjectData::ObjectType::Ability, "A000"};
    spell.parentRawcode = "AHhb";
    for (const std::uint32_t level : {1u, 2u}) {
        ObjectData::ObjectModification effect;
        effect.key.fieldId = "atat";
        effect.key.level = level;
        effect.value = ObjectData::AssetPathValue{"Units\\Foo.mdl,war3mapImported\\Hero.mdl"};
        spell.modifications.push_back(effect);
    }
    const std::vector units{hero};
    const std::vector abilities{spell};
    std::vector<ProjectSearchObjectSource> objects(2);
    objects[0].type = ObjectData::ObjectType::Unit;
    objects[0].records = units;
    objects[0].appearance = *appearance.value;
    objects[1].type = ObjectData::ObjectType::Ability;
    objects[1].records = abilities;

    MapData::SoundsDocument sounds;
    MapData::SoundRecord sound{};
    sound.name = "gg_snd_Other";
    sound.filePath = "Sound\\Other.wav";
    sounds.entries.push_back(sound);
    MapData::MapSettings settings;
    settings.formatVersion = 25;
    settings.tileset = 'L';
    settings.custom.emplace();
    settings.loadingScreen.path = kModel;
    const auto w3s = sounds.Serialize();
    const auto w3i = settings.Serialize();
    Expect(w3s.Succeeded() && w3i.Succeeded(), "synthetic map data");
    const std::string strings = "STRING 5\r\n{\r\nwar3mapImported\\Hero.mdx\r\n}\r\n";
    const auto* text = reinterpret_cast<const std::byte*>(strings.data());
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3map.w3s", *w3s.value}, {"war3map.w3i", *w3i.value},
        {"war3map.wts", std::vector<std::byte>(text, text + strings.size())}});

    const auto usages = FindResourceUsages({&triggers, objects, &map}, ResourcePathMatcher(kModel));
    std::string found;
    for (const auto& usage : usages)
        found += usage.ownerId + '/' + std::to_string(static_cast<int>(usage.place)) + '/' + usage.detail + (usage.disabled ? "/off" : "") + '\n';
    Expect(found ==
        "trigger:7/2/\n"
        "trigger:7/2//off\n"
        "trigger:7/2/\n"
        "trigger:header/7/2\n"
        "trigger:8/7/3\n"
        "variable:HeroModel/6/war3mapImported\\Hero.mdx\n"
        "object:unit:h000/4/umdl\n"
        "object:unit:hkni/4/umdl\n"
        "object:ability:A000/4/atat\n"
        "settings/9/\n", "places in document order:\n" + found);
    Expect(usages[0].ecaIndex == 0u && usages[1].ecaIndex == 1u && usages[2].ecaIndex == 2u, "statements keep their index");

    const auto sound0 = FindResourceUsages({&triggers, objects, &map}, ResourcePathMatcher("Sound\\Other.wav"));
    Expect(sound0.size() == 1 && sound0[0].module == UsageModule::Sounds && sound0[0].owner == "gg_snd_Other" && sound0[0].placementIndex == 0u,
        "sound definition with its row");
    Expect(FindResourceUsages({&triggers, objects, &map}, ResourcePathMatcher("war3mapImported\\Nobody.mdx")).empty(), "nobody uses it");
    Expect(FindResourceUsages({}, ResourcePathMatcher(kModel)).empty(), "nothing loaded");
}

} // namespace

int main() {
    try {
        TestPathForms();
        TestCompanions();
        TestVariations();
        TestLuaModules();
        TestMentions();
        TestPlaces();
        std::cout << "ResourceUsages tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ResourceUsages test failure: " << error.what() << '\n';
        return 1;
    }
}
