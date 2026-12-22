#include "CollabTestSupport.h"

#include "War3MapCore/Collab/AssetItems.h"
#include "War3MapCore/GameUi/UiDescriptionEdit.h"
#include "War3MapCore/Services/ImportPayloadPolicy.h"

namespace CollabTest {
namespace {
std::string Bytes(const AssetItem& item) { return *EncodeAssetItem(item); }
std::string File(std::string_view path, std::string_view bytes, bool draft = false) { return Bytes({true, draft, path, bytes}); }

void TestKeys() {
    const auto roof = MakeAssetItemKey("war3mapImported\\Roof.blp");
    Require(roof && roof->kind == ItemKind::Asset, "a normal import path");
    Require(MakeAssetItemKey("WAR3MAPIMPORTED\\roof.BLP") == roof && MakeAssetItemKey("war3mapImported/roof.blp") == roof, "letter case and slashes do not matter");
    Require(MakeAssetItemKey("war3mapImported\\Floor.blp") != roof, "other files are other items");
    for (const auto* path : {"", "..\\secret.txt", "C:\\secret.txt", "war3map.w3e", "war3map.wtg", "(listfile)"})
        Require(!MakeAssetItemKey(path), std::string("not an import path: ") + path);
    Require(!MakeAssetItemKey(std::string(300, 'a')), "the path is too long");
}

void TestValues() {
    const auto key = *MakeAssetItemKey("Sound\\horn.mp3");
    const std::string sound("\0\1\2horn", 7);
    const auto stored = File("Sound\\Horn.mp3", sound);
    const auto read = DecodeAssetItem(stored);
    Require(read && read->present && !read->draft && read->path == "Sound\\Horn.mp3" && read->bytes == sound, "a file survives");
    Require(ReadableAssetItem(key, MakeItemValue(stored)), "the file belongs to its path");
    Require(!ReadableAssetItem(key, MakeItemValue(File("Sound\\drum.mp3", sound))), "a file under a foreign path is refused");
    Require(!ReadableAssetItem({ItemKind::Asset, "Sound\\Horn.mp3"}, MakeItemValue(stored)), "an id that is not in its one spelling is refused");
    Require(!ReadableAssetItem(key, nullptr), "no value");
    const auto gone = DecodeAssetItem(Bytes({}));
    Require(gone && !gone->present, "a deleted file");
    Require(!DecodeAssetItem(Bytes({false, false, "Sound\\horn.mp3", {}})) && !DecodeAssetItem(Bytes({false, false, {}, "x"})), "a deleted file has no content");
    for (std::size_t size = 0; size < 4; ++size) Require(!DecodeAssetItem(stored.substr(0, size)), "cut off");
    const std::string big(kMaximumAssetBytes, 'x'), draft(Services::ImportPayloadPolicy::luaDraftBytes, '-');
    Require(DecodeAssetItem(File("a.txt", big)) && !DecodeAssetItem(File("a.txt", big + "x")), "the size limit");
    Require(DecodeAssetItem(File("a.lua", draft, true)) && !DecodeAssetItem(File("a.lua", draft + "-", true)) && DecodeAssetItem(File("a.lua", draft + "-")), "the limit for Lua drafts");
}

void TestMerges() {
    const auto lua = *MakeAssetItemKey("scripts\\wave.lua");
    const std::string start = "local wave = 1\nlocal count = 10\nlocal rest = 30\n";
    const auto merge = [&](const std::string& theirs, const std::string& mine) { return MergeAssetSide(lua, File("scripts\\wave.lua", start), theirs, mine); };
    const auto text = [](const MergedItem& merged) { return std::string(DecodeAssetItem(*merged.value)->bytes); };

    auto merged = merge(File("scripts\\wave.lua", "local wave = 2\nlocal count = 10\nlocal rest = 30\n"), File("scripts\\wave.lua", "local wave = 1\nlocal count = 10\nlocal rest = 45\n"));
    Require(merged.conflicts.empty() && text(merged) == "local wave = 2\nlocal count = 10\nlocal rest = 45\n", "different lines are both kept");

    merged = merge(File("scripts\\wave.lua", "local wave = 2\nlocal count = 10\nlocal rest = 30\n"), File("scripts\\wave.lua", "local wave = 3\nlocal count = 10\nlocal rest = 30\n"));
    Require(merged.conflicts.size() == 1 && merged.conflicts.front().field == "lines" && text(merged) == "local wave = 2\nlocal count = 10\nlocal rest = 30\n", "the first one wins on the same line");

    merged = merge(File("scripts\\wave.lua", start), File("Scripts\\Wave.lua", start, true));
    Require(merged.conflicts.empty() && DecodeAssetItem(*merged.value)->path == "Scripts\\Wave.lua" && DecodeAssetItem(*merged.value)->draft, "a changed spelling and the draft mark are kept");

    // 一边删掉、一边修改，和两边都换掉一张图：先到的算数，后到的一方会知道。
    merged = merge(Bytes({}), File("scripts\\wave.lua", start + "wave = 4\n"));
    Require(merged.conflicts.size() == 1 && !DecodeAssetItem(*merged.value)->present, "deleted first");
    const auto roof = *MakeAssetItemKey("war3mapImported\\roof.blp");
    merged = MergeAssetSide(roof, File("war3mapImported\\roof.blp", "BLP1 a"), File("war3mapImported\\roof.blp", "BLP1 b"), File("war3mapImported\\roof.blp", "BLP1 c"));
    Require(merged.conflicts.size() == 1 && merged.conflicts.front().field == "content" && text(merged) == "BLP1 b", "pictures are not mixed");
}

// ---- 两个人同时改一个界面 ----
using GameUi::UiDescription;
UiDescription Edited(const UiDescription& from, const std::string& edits) {
    auto done = GameUi::ApplyUiEdits(from, edits);
    Require(done.Succeeded(), "edit the interface: " + Reason(done.diagnostics) + " " + edits);
    return std::move(*done.value);
}
UiDescription StartInterface() {
    auto fresh = GameUi::NewUiDescription("hud", "HUD");
    Require(fresh.Succeeded(), "a new interface");
    return Edited(*fresh.value, R"([
        {"op":"set_values","values":[{"id":"hp","type":"real","default":1},{"id":"mana","type":"real","default":1}]},
        {"op":"add_frame","frame":{"id":"back","type":"panel","anchors":[{"point":"CENTER","to":"screen"}],"width":0.3,"height":0.1}},
        {"op":"add_frame","parent":"back","frame":{"id":"title","type":"text","anchors":[{"point":"TOP"}],"text":"HP"}},
        {"op":"add_frame","parent":"back","frame":{"id":"fill","type":"bar","anchors":[{"point":"CENTER"}],"width":0.2,"height":0.02,"value":{"value":"hp"}}},
        {"op":"add_frame","frame":{"id":"close","type":"button","anchors":[{"point":"TOPRIGHT","to":"back"}],"width":0.03,"height":0.03}},
        {"op":"set_events","events":[{"id":"close_click","frame":"close","on":"click"}]},
        {"op":"set_states","states":[{"id":"cut","set":[{"frame":"title","text":"CUT"}]}]}
    ])");
}
struct InterfaceMerge { UiDescription text; std::vector<MergeConflict> conflicts; std::vector<RenamedItem> renamed; };
InterfaceMerge MergeInterfaces(const UiDescription& base, const UiDescription& theirs, const UiDescription& mine) {
    const auto key = *MakeAssetItemKey("AudastraUI\\hud.json");
    const auto file = [](const UiDescription& description) { return MakeItemValue(File("AudastraUI\\hud.json", GameUi::SerializeUiDescription(description))); };
    auto merged = MergeItems(key, file(base), file(theirs), file(mine));
    Require(ReadableAssetItem(key, merged.value), "the merged file is sound");
    auto parsed = GameUi::ParseUiDescription(DecodeAssetItem(*merged.value)->bytes);
    Require(parsed.Succeeded(), "the merged interface is sound: " + Reason(parsed.diagnostics));
    for (const auto& conflict : merged.conflicts) Require(conflict.field != "content", "merged part by part");
    Require(merged.conflicts.empty() == (merged.mineWins == nullptr), "a clash can be turned around");
    return {std::move(*parsed.value), std::move(merged.conflicts), std::move(merged.renamed)};
}
bool Clashed(const InterfaceMerge& merged, std::string_view field) { return std::ranges::any_of(merged.conflicts, [&](const auto& conflict) { return conflict.field == field; }); }

void TestInterfaces() {
    const auto start = StartInterface();
    const auto edit = [&](const std::string& edits) { return Edited(start, "[" + edits + "]"); };
    const auto frame = [](const InterfaceMerge& merged, std::string_view id) { return GameUi::FindUiFrame(merged.text, id); };
    const std::string wider = R"({"op":"set_frame","frame":"back","fields":{"width":0.4}})", taller = R"({"op":"set_frame","frame":"back","fields":{"height":0.2}})";

    auto merged = MergeInterfaces(start, edit(wider), edit(taller + R"(,{"op":"set_frame","frame":"title","fields":{"text":"Health"}})"));
    Require(merged.conflicts.empty() && frame(merged, "back")->width == 0.4 && frame(merged, "back")->height == 0.2 && frame(merged, "title")->text == "Health", "both changed the same part, different fields");

    merged = MergeInterfaces(start, edit(wider), edit(R"({"op":"set_frame","frame":"back","fields":{"width":0.5}})"));
    Require(merged.conflicts.size() == 1 && Clashed(merged, "back.width") && frame(merged, "back")->width == 0.4, "the same field: the first one wins");

    // 两边各加一个部件，编辑器起的编号正好相同。
    const std::string icon = R"({"op":"add_frame","parent":"back","frame":{"id":"panel1","type":"backdrop","anchors":[{"point":"LEFT"}],"width":0.05,"height":0.05,"texture":"a.blp"}})",
        other = R"({"op":"add_frame","parent":"back","frame":{"id":"panel1","type":"button","anchors":[{"point":"RIGHT"}],"width":0.02,"height":0.02}},)"
                R"({"op":"add_frame","frame":{"id":"label1","type":"text","anchors":[{"point":"LEFT","to":"panel1"}],"text":"x"}},)"
                R"({"op":"set_events","events":[{"id":"close_click","frame":"close","on":"click"},{"id":"panel1_click","frame":"panel1","on":"click"}]})";
    merged = MergeInterfaces(start, edit(icon), edit(other));
    Require(merged.conflicts.empty() && merged.renamed.size() == 1 && merged.renamed.front().from == "panel1", "two new parts with one id");
    const auto moved = merged.renamed.front().to;
    Require(frame(merged, "panel1")->type == GameUi::UiFrameType::Backdrop && frame(merged, moved)->type == GameUi::UiFrameType::Button, "both new parts are there");
    Require(frame(merged, "label1")->anchors.front().targetId == moved && merged.text.events.size() == 2 && merged.text.events.back().frame == moved, "what belongs to the renamed part follows it");
    Require(merged.text.frames.front().children.size() == 4, "the new parts are where they were added");

    // 一边删掉、另一边改过或正在用：先到的那边改的留下，后到的那边只收到提醒。
    const std::string drop = R"({"op":"remove_frame","frame":"title"})", renameTitle = R"({"op":"set_frame","frame":"title","fields":{"text":"Life"}})";
    merged = MergeInterfaces(start, edit(drop), edit(wider));
    Require(merged.conflicts.empty() && !frame(merged, "title") && merged.text.states.front().overrides.empty() && frame(merged, "back")->width == 0.4, "deleted parts stay deleted");
    merged = MergeInterfaces(start, edit(drop), edit(renameTitle));
    Require(Clashed(merged, "title") && !frame(merged, "title"), "deleted first");
    merged = MergeInterfaces(start, edit(renameTitle), edit(drop));
    Require(Clashed(merged, "title") && frame(merged, "title")->text == "Life", "changed first");
    merged = MergeInterfaces(start, edit(R"({"op":"set_events","events":[{"id":"close_click","frame":"close","on":"click"},{"id":"enter","frame":"title","on":"enter"}]})"), edit(drop));
    Require(Clashed(merged, "title") && frame(merged, "title") && merged.text.events.size() == 2, "a part with a new event is in use");
    const std::string dropBack = R"({"op":"set_frame","frame":"close","fields":{"anchors":[{"point":"CENTER","to":"screen"}]}},{"op":"remove_frame","frame":"back"})";
    merged = MergeInterfaces(start, edit(icon), edit(dropBack));
    Require(Clashed(merged, "back") && frame(merged, "back") && frame(merged, "panel1") && !frame(merged, "title"), "the parent of a new part is kept");
    merged = MergeInterfaces(start, edit(dropBack), edit(icon));
    Require(Clashed(merged, "panel1") && !frame(merged, "back") && !frame(merged, "panel1"), "a new part in a deleted one goes with it");
    merged = MergeInterfaces(start, edit(R"({"op":"add_frame","frame":{"id":"note","type":"text","anchors":[{"point":"TOP","to":"fill"}],"text":"n"}})"), edit(R"({"op":"remove_frame","frame":"fill"})"));
    Require(Clashed(merged, "fill") && frame(merged, "fill") && frame(merged, "note"), "a part that others hang on is kept");
    merged = MergeInterfaces(start, edit(R"({"op":"set_frame","frame":"title","fields":{"text":"{mana}"}})"), edit(R"({"op":"set_values","values":[{"id":"hp","type":"real","default":1}]})"));
    Require(GameUi::FindUiValue(merged.text, "mana") && frame(merged, "title")->text == "{mana}", "a value that is used again is kept");

    // 换了位置：不同的部件各走各的，互相放进对方里面时先到的算数。
    merged = MergeInterfaces(start, edit(R"({"op":"move_frame","frame":"title","parent":null,"index":0})"), edit(R"({"op":"set_frame","frame":"title","fields":{"text":"Up"}},{"op":"move_frame","frame":"close","parent":"back","index":0})"));
    Require(merged.conflicts.empty() && merged.text.frames.size() == 2 && merged.text.frames.front().id == "title" && merged.text.frames.front().text == "Up"
        && merged.text.frames.back().children.front().id == "close", "moved and changed");
    const auto apart = edit(R"({"op":"move_frame","frame":"title","parent":null},{"op":"move_frame","frame":"fill","parent":null},{"op":"set_frame","frame":"fill","fields":{"anchors":[{"point":"CENTER","to":"screen"}]}})");
    merged = MergeInterfaces(apart, Edited(apart, R"([{"op":"move_frame","frame":"title","parent":"fill"}])"), Edited(apart, R"([{"op":"move_frame","frame":"fill","parent":"title"}])"));
    Require(Clashed(merged, "fill.parent") && GameUi::UiFrameParentId(merged.text, "title") == "fill" && GameUi::UiFrameParentId(merged.text, "fill").empty(), "each into the other");
}
} // namespace

void TestAssetItems() {
    TestKeys();
    TestValues();
    TestMerges();
    TestInterfaces();
}

} // namespace CollabTest
