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
    Expect(count("war3mapImported\\Hero.mdx2") == 0 && count("war3mapImported\\Hero") == 0, "the whole name has to be there");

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
    const auto portrait = FindResourceCompanion("Units\\Hero_Portrait.mdx");
    Expect(portrait && portrait->name == "Units\\Hero.mdx" && portrait->matcher.IsValue("units\\hero.mdl"), "portrait follows its model");
    Expect(!FindResourceCompanion("war3mapImported\\BTNHero.blp") && !FindResourceCompanion(kModel) && !FindResourceCompanion("_Portrait.mdx"),
        "everything else is found by its own path");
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
        TestPlaces();
        std::cout << "ResourceUsages tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ResourceUsages test failure: " << error.what() << '\n';
        return 1;
    }
}
