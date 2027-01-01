#pragma once

#include "War3MapCore/Services/ObjectCommands.h"

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <stdexcept>

namespace War3Map::Tests {
using ObjectRow = std::map<std::string, std::string>;
inline std::vector<std::byte> ObjectBytes(std::string_view text) {
    std::vector<std::byte> bytes;
    for (const unsigned char value : text) bytes.push_back(static_cast<std::byte>(value));
    return bytes;
}
inline std::string ObjectTable(const std::vector<ObjectRow>& rows) {
    std::vector<std::string> columns{"ID"};
    for (const auto& row : rows) for (const auto& [key, value] : row) {
        (void)value;
        if (std::find(columns.begin(), columns.end(), key) == columns.end()) columns.push_back(key);
    }
    const auto quote = [](std::string_view value) {
        std::string result = "\"";
        for (const char ch : value) { result += ch; if (ch == '"') result += ch; }
        return result + '"';
    };
    std::string result = "ID;PWXL\n";
    for (std::size_t x = 0; x < columns.size(); ++x)
        result += "C;X" + std::to_string(x + 1) + ";Y1;K" + quote(columns[x]) + '\n';
    for (std::size_t y = 0; y < rows.size(); ++y) for (std::size_t x = 0; x < columns.size(); ++x) {
        const auto value = rows[y].find(columns[x]);
        if (value != rows[y].end()) result += "C;X" + std::to_string(x + 1) + ";Y" + std::to_string(y + 2) + ";K" + quote(value->second) + '\n';
    }
    return result + "E\n";
}

// 原创七类目录和元数据，不依赖或打包任何游戏资源。
struct ObjectCommandsFixture {
    struct Kind { ObjectData::ObjectType type; const char* base; const char* custom; const char* nameField; };
    inline static constexpr std::array kinds{
        Kind{ObjectData::ObjectType::Unit, "u001", "U001", "unam"},
        Kind{ObjectData::ObjectType::Ability, "A001", "A101", "anam"},
        Kind{ObjectData::ObjectType::Item, "i001", "I001", "inam"},
        Kind{ObjectData::ObjectType::Buff, "B001", "B101", "fnam"},
        Kind{ObjectData::ObjectType::Upgrade, "R001", "R101", "gnam"},
        Kind{ObjectData::ObjectType::Doodad, "D001", "D101", "dnam"},
        Kind{ObjectData::ObjectType::Destructable, "b001", "b101", "bnam"},
    };
    ObjectData::StandardObjectCatalog standard;
    ObjectData::ObjectFieldSchema schema;
    std::array<std::unique_ptr<ObjectData::LniObjectDocument>, 7> documents;

    // modelFields：为装饰物与单位追加模型字段（dfil/umdl，原值 Base\Model.mdl），供摆放导入等测试新建类型后写模型。
    // poseFields：可破坏物 b001 写固定朝向 90° 和只有 0.9 一档的缩放（和原版的门一样）；
    // 装饰物 D001 朝向不限，大小可以在 0.8 到 1.2 之间随机（和原版的石头一样）。
    // nameFields：单位 u001 是战役单位，有两个专名和编辑器后缀，编辑器里显示“甲名 (测试)”。
    // targetFields：技能 A001 有三级，“目标允许”原版前两级写着 ground。
    explicit ObjectCommandsFixture(bool modelFields = false, bool poseFields = false, bool nameFields = false, bool targetFields = false) {
        using namespace ObjectData;
        std::map<std::string, std::string> files;
        CatalogLoadOptions catalogOptions; catalogOptions.stringFiles.clear();
        ObjectFieldSchemaOptions schemaOptions; schemaOptions.stringFiles.clear();
        schemaOptions.worldEditDataFile = "world.txt"; schemaOptions.unitEditorDataFile = "editor.txt";
        files["world.txt"] = "[ObjectEditorCategories]\nstats=状态\n";
        files["editor.txt"] = "[unitRace]\n00=human,人类\n01=orc,兽族\nNumValues=2\n";
        for (const auto& kind : kinds) {
            const std::string prefix(ToString(kind.type));
            // 和游戏的数据一样：魔法效果没有 Name，只有给编辑器看的 EditorName；科技的名字按等级写。
            const std::string nameField = kind.type == ObjectType::Buff ? "EditorName" : "Name";
            std::vector<ObjectRow> data{{{"ID", kind.base}, {nameField, "原始对象"}, {"HP", "100"},
                {"scale", "1"}, {"race", "human"}, {"special", "0"}, {"abilList", "A001"},
                {"code", kind.base}, {"DataA1", "10"}, {"DataA2", "20"}, {"DataB1", "1"}, {"DataB2", "2"}}};
            if (targetFields && kind.type == ObjectType::Ability)
                for (const auto& [field, value] : {std::array{"levels", "3"}, std::array{"targs1", "ground"}, std::array{"targs2", "ground"}}) data.front()[field] = value;
            std::vector<ObjectRow> metadata{{{"ID", kind.nameField}, {"field", nameField}, {"slk", "Profile"},
                {"index", "0"}, {"type", "string"}, {"displayName", "名称"}}};
            if (kind.type == ObjectType::Upgrade) {
                metadata.front()["repeat"] = "1";
                // 科技的效果：编号与游戏的相同，“生命值奖励”有专门的提醒。
                data.front()["effect1"] = "rhpx";
                metadata.push_back({{"ID", "gef1"}, {"field", "effect1"}, {"slk", "UpgradeData"}, {"type", "upgradeEffect"}, {"displayName", "效果"}});
            }
            if (kind.type == ObjectType::Unit) {
                metadata.push_back({{"ID", "uhpm"}, {"field", "HP"}, {"slk", "UnitBalance"}, {"type", "int"},
                    {"displayName", "生命上限"}, {"minVal", "1"}, {"maxVal", "1000"}});
                metadata.push_back({{"ID", "ussc"}, {"field", "scale"}, {"slk", "UnitUI"}, {"type", "real"}, {"minVal", "0.1"}, {"maxVal", "10"}});
                metadata.push_back({{"ID", "urac"}, {"field", "race"}, {"slk", "UnitData"}, {"type", "unitRace"}});
                metadata.push_back({{"ID", "uspe"}, {"field", "special"}, {"slk", "UnitData"}, {"type", "bool"}});
                for (const auto& [id, index, most] : {std::array{"ubpx", "0", "3"}, std::array{"ubpy", "1", "2"}})
                    metadata.push_back({{"ID", id}, {"field", "Buttonpos"}, {"slk", "Profile"}, {"type", "int"}, {"index", index},
                        {"displayName", "按钮位置"}, {"minVal", "0"}, {"maxVal", most}});
                metadata.push_back({{"ID", "uabi"}, {"field", "abilList"}, {"slk", "UnitAbilities"}, {"type", "abilityList"}, {"canBeEmpty", "1"}});
                if (nameFields) {
                    for (const auto& [field, value] : {std::array{"campaign", "1"}, std::array{"Propernames", "甲名,乙名"}, std::array{"EditorSuffix", "(测试)"}})
                        data.front()[field] = value;
                    metadata.push_back({{"ID", "ucam"}, {"field", "campaign"}, {"slk", "UnitUI"}, {"type", "bool"}});
                    metadata.push_back({{"ID", "upro"}, {"field", "Propernames"}, {"slk", "Profile"}, {"type", "stringList"}});
                    metadata.push_back({{"ID", "unsf"}, {"field", "EditorSuffix"}, {"slk", "Profile"}, {"type", "string"}});
                }
            }
            if (kind.type == ObjectType::Ability && targetFields) {
                metadata.push_back({{"ID", "alev"}, {"field", "levels"}, {"slk", "AbilityData"}, {"type", "int"}});
                metadata.push_back({{"ID", "atar"}, {"field", "targs"}, {"slk", "AbilityData"}, {"type", "targetList"}, {"repeat", "4"}});
            }
            if (kind.type == ObjectType::Ability) {
                metadata.push_back({{"ID", "adat"}, {"field", "Data"},
                    {"slk", "AbilityData"}, {"type", "int"}, {"repeat", "4"}, {"data", "1"}, {"useSpecific", "A001"}});
                // 召唤数量：编号与游戏的相同，填负数有专门的提示。
                metadata.push_back({{"ID", "Hwe2"}, {"field", "Data"}, {"slk", "AbilityData"}, {"type", "int"}, {"repeat", "4"},
                    {"data", "2"}, {"useSpecific", "A001"}, {"displayName", "召唤数量"}, {"minVal", "1"}, {"maxVal", "24"}});
                // 按钮位置：普通和关闭状态有原来的值，学习菜单没有填。
                for (const auto& [id, field, index, most] : {std::array{"abpx", "Buttonpos", "0", "3"}, std::array{"abpy", "Buttonpos", "1", "2"},
                        std::array{"aubx", "UnButtonpos", "0", "3"}, std::array{"auby", "UnButtonpos", "1", "2"},
                        std::array{"arpx", "Researchbuttonpos", "0", "3"}, std::array{"arpy", "Researchbuttonpos", "1", "2"}})
                    metadata.push_back({{"ID", id}, {"field", field}, {"slk", "Profile"}, {"type", "int"}, {"index", index},
                        {"displayName", "按钮位置"}, {"minVal", "0"}, {"maxVal", most}});
            }
            if (kind.type == ObjectType::Doodad) {
                // 有两种变化；和原版的表一样，用不到的第 3 种也写着颜色。
                for (const auto& [field, value] : {std::array{"numVar", "2"}, std::array{"vertR01", "255"}, std::array{"vertR02", "200"}, std::array{"vertR03", "150"}})
                    data.front()[field] = value;
                metadata.push_back({{"ID", "dvar"}, {"field", "numVar"}, {"slk", "DoodadData"}, {"type", "int"}, {"minVal", "1"}, {"maxVal", "10"}});
                metadata.push_back({{"ID", "dvr1"}, {"field", "vertR"}, {"slk", "DoodadData"}, {"type", "int"}, {"repeat", "10"},
                    {"displayName", "红色"}, {"minVal", "0"}, {"maxVal", "255"}});
            }
            const bool modeled = modelFields && (kind.type == ObjectType::Doodad || kind.type == ObjectType::Unit);
            if (modeled) {
                data.front()["file"] = "Base\\Model.mdl";
                metadata.push_back({{"ID", kind.type == ObjectType::Doodad ? "dfil" : "umdl"}, {"field", "file"},
                    {"slk", "Profile"}, {"index", "0"}, {"type", "string"}, {"displayName", "模型"}});
            }
            if (poseFields && (kind.type == ObjectType::Destructable || kind.type == ObjectType::Doodad)) {
                const bool gate = kind.type == ObjectType::Destructable;
                const std::string first = gate ? "b" : "d", table = gate ? "DestructableData" : "DoodadData";
                for (const auto& [id, field, value] : {std::array{"fxr", "fixedRot", gate ? "90" : "-1"},
                        std::array{"mis", "minScale", gate ? "0.9" : "0.8"}, std::array{"mas", "maxScale", gate ? "0.9" : "1.2"}}) {
                    data.front()[field] = value;
                    metadata.push_back({{"ID", first + id}, {"field", field}, {"slk", table}, {"type", "unreal"}, {"minVal", "-1"}, {"maxVal", "360"}});
                }
                data.front()["canPlaceRandScale"] = gate ? "0" : "1";
                metadata.push_back({{"ID", first + "cpr"}, {"field", "canPlaceRandScale"}, {"slk", table}, {"type", "bool"}});
            }
            files[prefix + ".slk"] = ObjectTable(data);
            files[prefix + ".meta"] = ObjectTable(metadata);
            files[prefix + ".txt"] = "[" + std::string(kind.base) + "]\n" + nameField + "=\"原始对象\"\n"
                + (modeled ? "file=Base\\Model.mdl\n" : "")
                + (kind.type == ObjectType::Ability ? "Buttonpos=2,1\nUnButtonpos=3,1\n" : "");
            catalogOptions.sources.push_back({kind.type, {prefix + ".slk"}, {prefix + ".txt"}});
            schemaOptions.sources.push_back({kind.type, prefix + ".meta"});
            auto parsed = LniObjectCodec(kind.type).Parse({});
            const auto* document = parsed.Succeeded() ? dynamic_cast<const LniObjectDocument*>(parsed.document.get()) : nullptr;
            if (!document) throw std::runtime_error("fixture empty LNI");
            documents[static_cast<std::size_t>(kind.type)] = std::make_unique<LniObjectDocument>(*document);
        }
        const StandardObjectCatalog::FileReader reader = [&files](const std::string& name) {
            const auto found = files.find(name);
            return found == files.end() ? Result<std::vector<std::byte>>::Failure("Test", "missing", name) :
                Result<std::vector<std::byte>>::Success(ObjectBytes(found->second));
        };
        auto loadedStandard = StandardObjectCatalog::Load(reader, catalogOptions);
        auto loadedSchema = ObjectFieldSchema::Load(reader, schemaOptions);
        if (!loadedStandard.Succeeded() || !loadedSchema.Succeeded()) throw std::runtime_error("fixture catalog/schema");
        standard = std::move(*loadedStandard.value); schema = std::move(*loadedSchema.value);
    }
    Services::ObjectCommandContext Context(ObjectData::ObjectType type) const {
        Services::ObjectCommandContext context;
        context.type = type; context.standard = &standard; context.schema = &schema;
        for (std::size_t i = 0; i < documents.size(); ++i) context.documents[i] = documents[i].get();
        context.document = context.documents[static_cast<std::size_t>(type)];
        return context;
    }
};
} // namespace War3Map::Tests
