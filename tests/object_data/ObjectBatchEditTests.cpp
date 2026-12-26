#include "War3MapCore/ObjectData/ObjectBatchEdit.h"
#include "War3MapCore/ObjectData/LevelAutofill.h"
#include "War3MapCore/ObjectData/LevelCount.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>

namespace {

using namespace War3Map::ObjectData;

void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

std::vector<std::byte> Bytes(std::string_view value) {
    const auto* begin = reinterpret_cast<const std::byte*>(value.data());
    return {begin, begin + value.size()};
}

void AtomicBatch() {
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes(
        "[hfoo]\nuhpm=420\n\n[hrif]\nuhpm=360\n"));
    Require(parsed.Succeeded(), "synthetic batch document parses");
    const auto* source = dynamic_cast<LniObjectDocument*>(parsed.document.get());
    Require(source != nullptr, "document type");
    const auto fingerprint = source->DocumentFingerprint();
    const std::array targets{ObjectKey{ObjectType::Unit, "hfoo"}, ObjectKey{ObjectType::Unit, "hrif"}};
    const ModificationKey health{"uhpm"};
    const auto changed = ApplyBatchModification(*source, targets, health, std::int32_t{975});
    Require(changed.Succeeded(), "batch edit succeeds");
    Require(source->DocumentFingerprint() == fingerprint, "source remains unchanged until caller commits");
    for (const auto& key : targets) {
        const auto* record = changed.value->FindObject(key);
        Require(record && record->modifications.size() == 1
            && std::get<std::int32_t>(record->modifications[0].value) == 975,
            "each target receives the same final value");
    }
    auto invalid = targets;
    invalid[1].rawcode = "miss";
    Require(!ApplyBatchModification(*source, invalid, health, std::int32_t{120}).Succeeded(),
        "one missing target rejects the entire batch");
    invalid = targets;
    invalid[1] = invalid[0];
    Require(!ApplyBatchModification(*source, invalid, health, std::int32_t{120}).Succeeded(),
        "duplicate target rejects the batch");
    invalid = targets;
    invalid[1].type = ObjectType::Ability;
    Require(!ApplyBatchModification(*source, invalid, health, std::int32_t{120}).Succeeded(),
        "cross-type batch rejects instead of guessing a field mapping");
    Require(source->DocumentFingerprint() == fingerprint, "all failed batches leave source unchanged");
    // 有歧义的文档整份不改，并且说得出原因。
    const auto twice = LniObjectCodec(ObjectType::Unit).Parse(Bytes("[hfoo]\nuhpm=420\n\n[hrif]\nuhpm=360\n\n[hfoo]\nuhpm=1\n"));
    const auto* ambiguous = dynamic_cast<const LniObjectDocument*>(twice.document.get());
    Require(ambiguous && !ambiguous->IsStructurallySafe(), "the same object twice is ambiguous");
    const auto refused = ApplyBatchModification(*ambiguous, targets, health, std::int32_t{975});
    Require(!refused.Succeeded() && !refused.diagnostics.empty() && !refused.diagnostics.front().message.empty(), "a refused batch always says why");
}

// 每个物体的内容，不看行的先后。
std::map<std::string, std::string> Contents(const LniObjectDocument& document) {
    std::map<std::string, std::string> rows;
    for (const auto& record : document.Objects()) {
        std::set<std::string> fields;
        for (const auto& field : record.modifications)
            fields.insert(field.key.fieldId + "/" + std::to_string(field.key.level.value_or(0)) + "=" + ValueToDisplayString(field.value) + (field.valueWasOpaque ? "?" : ""));
        auto& row = rows[record.key.rawcode];
        Require(row.empty(), "one record per object");
        row = record.parentRawcode.value_or("-");
        for (const auto& field : fields) row += "|" + field;
    }
    return rows;
}
std::string Text(const LniObjectDocument& document) {
    const auto bytes = LniObjectCodec(document.Type()).Serialize(document); // 会重新解析一遍，行号错了就过不去
    Require(bytes.Succeeded(), "the edited document can be written");
    return {reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()};
}

// 一起改和一个一个改，结果必须一样；改不了的那个保持原样，其余照常生效。
void ManyObjectsAtOnce() {
    const auto code = [](unsigned number) { return std::string{'u', '0', static_cast<char>('0' + number / 10), static_cast<char>('0' + number % 10)}; };
    std::string text = "-- head\n\n";
    for (unsigned i = 0; i < 30; ++i) {
        text += "[" + code(i) + "]\n";
        if (i % 3) text += "_parent = \"hfoo\"\n";
        text += "-- note " + std::to_string(i) + "\nuhpm = " + std::to_string(100 + i) + "\n";
        if (i % 4 == 0) text += "utip = [=[\nline one\nline two]=]\n";
        if (i % 5 == 0) text += "ucut = { 1, 2 }\n"; // 不认识的写法，只能原样保留
        text += i % 2 ? "\n" : "";
    }
    text += "[last]\nuhpm = 1"; // 文件末尾没有换行
    std::mt19937 random(77);
    for (int round = 0; round < 60; ++round) {
        auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes(text));
        Require(parsed.Succeeded(), "sample parses");
        auto single = *dynamic_cast<LniObjectDocument*>(parsed.document.get());
        for (unsigned i = 0; i < 3; ++i) if (single.FindObject({ObjectType::Unit, code(1 + i * 3)})) {
            Require(single.CloneCustomObject({ObjectType::Unit, code(1 + i * 3)}, "c00" + std::to_string(i)).Succeeded(), "copy");
            Require(single.CloneCustomObject({ObjectType::Unit, "c00" + std::to_string(i)}, "d00" + std::to_string(i)).Succeeded(), "copy of a copy");
        }
        auto together = single;
        std::vector<ObjectKey> keys;
        std::vector<unsigned> kinds;
        for (int i = 0; i < 24; ++i) {
            const auto pick = random() % 40;
            keys.push_back({ObjectType::Unit, pick < 34 ? code(pick) : pick == 34 ? "last" : pick < 38 ? "c00" + std::to_string(pick - 35) : "d00" + std::to_string(pick - 38)});
            kinds.push_back(random() % 7);
        }
        const auto change = [&](LniObjectDocument& document, const ObjectKey& key, std::size_t index) {
            const auto value = static_cast<std::int32_t>(1000 + index);
            switch (kinds[index]) {
            case 0: return document.FindObject(key) != nullptr && document.RemoveSharedObject(key).Succeeded();
            case 1: // 删掉重建，换了底子
                if (document.FindObject(key) && !document.RemoveSharedObject(key).Succeeded()) return false;
                if (!document.AddObject(key.rawcode, "hpea").Succeeded()) return false;
                document.MarkCreated(key.rawcode);
                return document.SetModification(key, {"uhpm"}, value).Succeeded();
            case 2: return document.AddOriginalObject(key.rawcode).Succeeded() && document.SetModification(key, {"umvs"}, value).Succeeded();
            case 3: // 改到一半失败
                (void)document.SetModification(key, {"uhpm"}, std::int32_t{-5});
                return document.SetModification(key, {"ucut"}, value).Succeeded() && document.RemoveModification(key, {"none"}).Succeeded();
            case 4: document.MarkAppearanceFieldEdited(key.rawcode, {"utip"}); return document.SetModification(key, {"utip"}, std::string("a\nb ") + std::to_string(index)).Succeeded();
            case 5: return document.RemoveModification(key, {"uhpm"}).Succeeded();
            default: return document.SetModification(key, {"new" + std::to_string(index % 5)}, value).Succeeded() && document.SetModification(key, {"uhpm"}, value).Succeeded();
            }
        };
        std::vector<ObjectKey> expected;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            auto attempt = single;
            if (change(attempt, keys[i], i)) single = std::move(attempt); else expected.push_back(keys[i]);
        }
        const auto refused = together.EditObjects(keys, change);
        Require(refused == expected, "the same objects are refused");
        Require(Contents(together) == Contents(single), "editing together gives the same content");
        Require(together.AppearanceEditTag() == single.AppearanceEditTag(), "the same appearance marks");
        const auto sources = [](const LniObjectDocument& document) {
            std::set<std::string> rows;
            for (const auto& source : document.CloneSources()) rows.insert(source.newRawcode + "<" + source.sourceRawcode);
            return rows;
        };
        Require(sources(together) == sources(single), "the same copy sources");
        const auto written = Text(together);
        auto again = LniObjectCodec(ObjectType::Unit).Parse(Bytes(written));
        Require(again.Succeeded() && Contents(*dynamic_cast<LniObjectDocument*>(again.document.get())) == Contents(single), "the written text says the same");
        for (unsigned i = 0; i < 30; ++i) {
            if (std::ranges::find(keys, ObjectKey{ObjectType::Unit, code(i)}) != keys.end()) continue;
            Require(written.find("-- note " + std::to_string(i) + "\n") != std::string::npos, "comments of untouched objects stay");
        }
        Require(written.starts_with("-- head\n\n"), "the head of the file stays");
    }
}

// 自动填充等级：上一级×因素 + 等级×因素 + 固定值；整数出现小数时报错不取整；文本替换等级记号。
void LevelAutofillSequences() {
    LevelAutofill damage;
    damage.startLevel = 2; damage.endLevel = 4; damage.base = 100; damage.previousFactor = 1; damage.levelFactor = 10; damage.constant = 5;
    const auto integers = ComputeLevelAutofill(damage, LevelAutofillKind::Integer);
    Require(integers.Succeeded() && integers.value->size() == 3, "integer sequence");
    Require((*integers.value)[0].level == 2 && (*integers.value)[0].text == "100", "start level keeps base");
    Require((*integers.value)[1].text == "135" && (*integers.value)[2].text == "180", "previous + level + constant");
    auto scaled = damage; scaled.previousFactor = 1.5; scaled.levelFactor = 0; scaled.constant = 0; scaled.base = 3;
    const auto fraction = ComputeLevelAutofill(scaled, LevelAutofillKind::Integer);
    Require(!fraction.Succeeded() && fraction.diagnostics.front().code == "AUTOFILL_INTEGER_FRACTION", "integer fraction rejected");
    const auto reals = ComputeLevelAutofill(scaled, LevelAutofillKind::Real);
    Require(reals.Succeeded() && (*reals.value)[1].text == "4.5" && (*reals.value)[2].text == "6.75", "real sequence");
    LevelAutofill text; text.startLevel = 1; text.endLevel = 3; text.baseText = "L#: #0"; text.levelToken = "#";
    const auto texts = ComputeLevelAutofill(text, LevelAutofillKind::Text);
    Require(texts.Succeeded() && (*texts.value)[2].text == "L3: 30", "level token replaced everywhere");
    auto backwards = damage; backwards.startLevel = 5;
    Require(!ComputeLevelAutofill(backwards, LevelAutofillKind::Integer).Succeeded(), "start after end rejected");
    auto huge = damage; huge.previousFactor = 1e10; huge.endLevel = 40;
    Require(!ComputeLevelAutofill(huge, LevelAutofillKind::Integer).Succeeded(), "integer overflow rejected");
}

// 技能等级数：提高时新等级沿用下面最近一级的值，已有值的等级与本来就在范围内的等级不动；不提高时不补。
void LevelCountFillsAddedLevels() {
    ObjectFieldDefinition levels; levels.objectType = ObjectType::Ability; levels.sourceField = "levels"; levels.sourceTable = "AbilityData";
    ObjectFieldDefinition damage; damage.objectType = ObjectType::Ability; damage.sourceField = "Data"; damage.repeat = 1; damage.data = 1;
    ObjectFieldDefinition cooldown; cooldown.objectType = ObjectType::Ability; cooldown.sourceField = "Cool"; cooldown.repeat = 1;
    Require(IsLevelCountField(levels) && !IsLevelCountField(damage), "levels field recognised");
    ObjectFieldDefinition variations; variations.objectType = ObjectType::Doodad; variations.sourceField = "numVar"; variations.sourceTable = "DoodadData";
    Require(IsLevelCountField(variations) && RepeatIndex({"dvr1", 0u, 0u, 3u}) == 3 && RepeatIndex({"Hbz1", 2u, 1u, {}}) == 2 && RepeatIndex({"uhpm", {}, {}, {}}) == 0,
        "the number of variations is the same for doodads");
    Require(!IsPerLevelField(damage, {"Hbz1", 0u, 1u, {}}) && IsPerLevelField(damage, {"Hbz1", 2u, 1u, {}}), "level 0 is not a level");
    Require(LevelCountValue(std::int32_t{4}) == 4u && !LevelCountValue(std::int32_t{0}) && !LevelCountValue(std::string("4")), "count value");
    const std::array<LevelFieldValue, 5> fields{{
        {{"Hbz1", 1u, 1u, {}}, &damage, 10.0f},
        {{"Hbz1", 2u, 1u, {}}, &damage, 20.0f},
        {{"Hbz1", 5u, 1u, {}}, &damage, 99.0f},  // 之前调高时写过、调低后保留的第 5 级
        {{"acdn", 1u, 0u, {}}, &cooldown, 8.0f},
        {{"anam", 0u, 0u, {}}, &levels, std::int32_t{1}},
    }};
    Require(FillAddedLevels(fields, 4, 4).empty() && FillAddedLevels(fields, 4, 2).empty(), "no raise, no fill");
    const auto added = FillAddedLevels(fields, 1, 6);
    // Hbz1：2 已有不动，3、4 沿用 2，5 已有不动，6 沿用 5；acdn：2..6 沿用 1。
    Require(added.size() == 8, "added level count");
    Require(added[0].key.fieldId == "Hbz1" && added[0].key.level == 3u && std::get<float>(added[0].value) == 20.0f, "carry level 2");
    Require(added[1].key.level == 4u && std::get<float>(added[1].value) == 20.0f, "carry to level 4");
    Require(added[2].key.level == 6u && std::get<float>(added[2].value) == 99.0f && added[2].key.dataIndex == 1u, "carry kept level 5");
    Require(added[3].key.fieldId == "acdn" && added[3].key.level == 2u && std::get<float>(added[7].value) == 8.0f
        && added[7].key.level == 6u && added[7].definition == &cooldown, "cooldown carried from level 1");
    // 已在原等级数以内但缺值的等级不补（不替作者编造低等级数据）。
    const std::array<LevelFieldValue, 1> sparse{{{{"acdn", 3u, 0u, {}}, &cooldown, 5.0f}}};
    const auto raised = FillAddedLevels(sparse, 4, 5);
    Require(raised.size() == 1 && raised[0].key.level == 5u && std::get<float>(raised[0].value) == 5.0f, "only above old count");
}

} // namespace

int main() {
    try {
        AtomicBatch();
        ManyObjectsAtOnce();
        LevelAutofillSequences();
        LevelCountFillsAddedLevels();
        std::cout << "ObjectBatchEdit: atomic multi-object edit and level autofill passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
