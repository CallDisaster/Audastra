#include "McpObjectTools.h"
#include "McpServer.h"
#include "../services/ObjectCommandsFixture.h"
#include "War3MapCore/MapDocument.h"

#include <QJsonDocument>
#include <QJsonArray>

#include <iostream>
#include <set>

namespace {
using namespace War3Map;
using namespace ObjectData;
using namespace Services;
using namespace Mcp;
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
QString Code(const QJsonObject& value) {
    const auto rows = value.value("diagnostics").toArray();
    return rows.isEmpty() ? QString{} : rows.first().toObject().value("code").toString();
}
struct Fixture {
    explicit Fixture(bool nameFields) : Fixture() { objects = Tests::ObjectCommandsFixture(false, false, nameFields); }
    Tests::ObjectCommandsFixture objects;
    McpServer server;
    std::uint64_t revision = 0;
    int commits = 0;
    bool rejectCommit = false;
    std::set<std::string> unclear; // 这些没有确定的引用，只是代码里查不清
    std::vector<ObjectDeletionAssessment> asked; // 宿主要去问作者的
    int asks = 0;
    std::size_t together = 0; // 查引用时说是和几个一起删
    ObjectToolHost host;
    Fixture() {
        host.identity = [&] { return QJsonObject{{"project_identity", "synthetic-map"}, {"revision", QString::number(revision)}}; };
        host.context = [&](ObjectType type) { return Result<ObjectCommandContext>::Success(objects.Context(type)); };
        host.commit = [&](const ObjectCommandPlan& plan) {
            if (rejectCommit) return Status::Failure("Test", "ATOMIC_HOST_REJECTED", "保存前拒绝，原文档不变。");
            auto& document = objects.documents[static_cast<std::size_t>(plan.subject.type)];
            if (document->DocumentFingerprint() != plan.before.DocumentFingerprint())
                return Status::Failure("Test", "STALE_PLAN", "not current");
            *document = plan.after; ++revision; ++commits; return Status::Ok();
        };
        host.needsAuthor = [&](std::vector<ObjectDeletionAssessment> found) { asked = std::move(found); ++asks; };
        host.audit = [&](const ObjectKey& key, std::span<const ObjectKey> batch) {
            together = batch.size();
            ObjectDeletionAssessment audit; audit.subject = key;
            if (unclear.contains(key.rawcode)) {
                audit.reasons.push_back({"possible-script-reference", "war3map.j", "代码里有同样的编号"});
                for (std::size_t line = 1; line <= 200; ++line) audit.scriptHints.push_back({"war3map.j", line * 20, line});
                audit.scriptHintCount = audit.scriptHints.size();
                return audit;
            }
            audit.disposition = ObjectDeletionDisposition::BlockedReferences;
            IndexedObjectReference reference; reference.rawcode = key.rawcode; reference.targetTypes = {key.type}; reference.exactType = true;
            reference.memberName = "unit.ini"; reference.location = "[U002]/uabi"; reference.fieldId = "uabi";
            audit.objectReferences.definite.push_back(reference);
            audit.coverage.push_back({"war3map.j", ReferenceInputState::Partial, "动态引用尚未证明"});
            audit.reasons.push_back({"reference", "unit.ini", "对象被实际字段引用"});
            return audit;
        };
        for (auto definition : ObjectToolDefinitions()) {
            const auto name = definition.name;
            definition.handler = [&, name](const QJsonObject& arguments) -> QJsonValue { return InvokeObjectTool(name, arguments, host); };
            server.RegisterTool(std::move(definition));
        }
    }
    QJsonObject Request(ObjectType type, bool write = false) const {
        QJsonObject result{{"kind", QString::fromUtf8(ToString(type))}};
        if (write) { result.insert("project_identity", "synthetic-map"); result.insert("expected_revision", QString::number(revision)); }
        return result;
    }
    QJsonObject Invoke(const QString& name, const QJsonObject& arguments) {
        const QJsonObject request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", name}, {"arguments", arguments}}}};
        const auto response = server.HandleMessage(QJsonDocument(request).toJson(QJsonDocument::Compact));
        Require(response.has_value(), "tool has response");
        if (response->error) return {{"ok", false}, {"rpc_error", *response->error}};
        const auto content = response->result.toObject().value("content").toArray();
        Require(content.size() == 1, "tool returns one bounded payload");
        return QJsonDocument::fromJson(content.first().toObject().value("text").toString().toUtf8()).object();
    }
};
void SevenKindsAndSharedSchemas() {
    Fixture f;
    const auto definitions = ObjectToolDefinitions();
    Require(definitions.size() == 8, "all eight object tools declared in one schema source");
    std::set<QString> names;
    for (const auto& tool : definitions) {
        names.insert(tool.name);
        Require(tool.inputSchema.value("additionalProperties").isBool() && !tool.inputSchema.value("additionalProperties").toBool(), "strict top-level schema");
        Require(!tool.description.isEmpty() && tool.maxResponseBytes != 0, "capability description and transport bound");
    }
    Require(names.contains("objects_set_fields") && names.contains("objects_delete") && names.contains("objects_field_options"), "A write/audit/options exposed");
    for (const auto& kind : Tests::ObjectCommandsFixture::kinds) {
        auto request = f.Request(kind.type);
        request.insert("page", QJsonObject{{"offset", 0}, {"limit", 1}});
        const auto listed = f.Invoke("objects_list", request);
        Require(listed.value("ok").toBool() && listed.value("total").toInt() == 1 && listed.value("items").toArray().size() == 1, "seven kinds bounded list");
        request = f.Request(kind.type); request.insert("id", kind.base);
        const auto fields = f.Invoke("objects_get", request);
        Require(fields.value("ok").toBool() && !fields.value("fields").toArray().isEmpty(), "seven kinds actual field metadata");
        request = f.Request(kind.type, true); request.insert("base_id", kind.base); request.insert("new_id", kind.custom); request.insert("name", "MCP 新名称");
        const auto created = f.Invoke("objects_create", request);
        Require(created.value("ok").toBool() && created.value("id").toString() == kind.custom && !created.value("saved").toBool(), "seven kinds shared command create");
    }
}
void NamesAsTheEditorShowsThem() {
    // 列表两个名字都给；按哪一个都查得到，按编号也行。
    Fixture f(true);
    for (const char* query : {"甲名", "原始", "(测试)", "u001"}) {
        auto request = f.Request(ObjectType::Unit); request.insert("query", query);
        const auto rows = f.Invoke("objects_list", request).value("items").toArray();
        Require(rows.size() == 1 && rows[0].toObject().value("name") == QStringLiteral("原始对象")
            && rows[0].toObject().value("display_name") == QStringLiteral("甲名 (测试)"), "both names listed and searched");
    }
    auto request = f.Request(ObjectType::Unit); request.insert("query", "乙名");
    Require(f.Invoke("objects_list", request).value("items").toArray().isEmpty(), "only the first proper name is shown");
}
void SetOptionsRevisionAndAtomicity() {
    Fixture f;
    auto request = f.Request(ObjectType::Unit); request.insert("field", "uabi");
    const auto options = f.Invoke("objects_field_options", request);
    Require(options.value("ok").toBool() && options.value("ordered_list").toBool() && options.value("items").toArray()[0].toObject().value("value") == "A001", "reference options from actual ability context");
    request = f.Request(ObjectType::Unit); request.insert("field", "urac");
    Require(f.Invoke("objects_field_options", request).value("total").toInt() == 2, "fixed enum options");
    request = f.Request(ObjectType::Unit); request.insert("field", "uspe");
    Require(f.Invoke("objects_field_options", request).value("items").toArray()[0].toObject().value("value").isBool(), "boolean options use booleans");
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 250}},
        QJsonObject{{"field", "uabi"}, {"value", QJsonArray{"A001", "A001"}}}});
    const auto oldRequest = request;
    const auto updated = f.Invoke("objects_set_fields", request);
    Require(updated.value("ok").toBool() && updated.value("revision").toString() == "1" && f.commits == 1, "batch publishes once with new revision");
    const auto snapshot = updated.value("changes").toObject().value("items").toArray().first().toObject();
    Require(snapshot.value("before").isObject() && snapshot.value("after").isObject(), "new override returns actual before/after objects");
    const auto before = snapshot.value("before").toObject().value("fields").toArray();
    Require(std::any_of(before.begin(), before.end(), [](const QJsonValue& row) { return row.toObject().value("field") == "uhpm" && row.toObject().value("value").toInt() == 100; }), "before includes inherited real value");
    Require(Code(f.Invoke("objects_set_fields", oldRequest)) == "OBJECT_REVISION_CONFLICT", "stale revision refuses");
    const auto fingerprint = f.objects.documents[0]->DocumentFingerprint();
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 300}}, QJsonObject{{"field", "uabi"}, {"value", QJsonArray{"A999"}}}});
    Require(!f.Invoke("objects_set_fields", request).value("ok").toBool(), "illegal trailing reference refuses whole batch");
    Require(f.commits == 1 && f.objects.documents[0]->DocumentFingerprint() == fingerprint, "no partial mutation or revision change");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 300}, {"unexpected", true}}});
    Require(!f.Invoke("objects_set_fields", request).value("ok").toBool(), "nested extra input not silently discarded");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 300}}}); f.rejectCommit = true;
    Require(Code(f.Invoke("objects_set_fields", request)) == "ATOMIC_HOST_REJECTED", "host refusal propagated");
    Require(f.objects.documents[0]->DocumentFingerprint() == fingerprint, "host rejection preserved state");
    request = f.Request(ObjectType::Unit); request.insert("page", QJsonObject{{"limit", 129}});
    Require(!f.Invoke("objects_list", request).value("ok").toBool(), "page cap enforced beyond generic schema validation");
}
void CompactTextTools() {
    Fixture f;
    auto request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
    request.insert("text", QStringLiteral("# 只写要改的行\n生命值 (uhpm) = 260  // 注释忽略\n技能 (uabi) = ['A001']\n"));
    const auto applied = f.Invoke("objects_apply_text", request);
    Require(applied.value("ok").toBool() && f.commits == 1 && !applied.value("saved").toBool(), "text edit commits once");
    request = f.Request(ObjectType::Unit); request.insert("id", "u001");
    const auto text = f.Invoke("objects_text", request).value("text").toString();
    Require(text.contains("(uhpm) = 260\n") && text.contains("(uabi) = ['A001']"), "text shows overridden fields");
    request.insert("all", true);
    Require(f.Invoke("objects_text", request).value("text").toString().size() > text.size(), "all lists inherited fields");
    request.insert("all", 1);
    Require(!f.Invoke("objects_text", request).value("ok").toBool(), "boolean argument type checked");
    const auto fingerprint = f.objects.documents[0]->DocumentFingerprint();
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
    request.insert("text", QStringLiteral("(uhpm) = 300\n\n(uabi) = ['A999']"));
    const auto rejected = f.Invoke("objects_apply_text", request);
    const auto message = rejected.value("diagnostics").toArray().first().toObject().value("message").toString();
    Require(!rejected.value("ok").toBool() && message.startsWith(QStringLiteral("第 3 行")), "plan failure located by line");
    request.insert("text", QStringLiteral("(uhpm) = abc"));
    Require(Code(f.Invoke("objects_apply_text", request)) == "OBJECT_TEXT_INVALID", "syntax error code");
    Require(f.commits == 1 && f.objects.documents[0]->DocumentFingerprint() == fingerprint, "rejected text changes nothing");
}
// 没有写值的字段默认不列；要了、或者点了名才有，读到的地址直接能写。
void FieldsWithoutAValue() {
    Fixture f;
    auto request = f.Request(ObjectType::Unit); request.insert("id", "u001");
    const auto read = [&](const char* field) {
        for (const auto& row : f.Invoke("objects_get", request).value("fields").toArray())
            if (row.toObject().value("field") == field) return row.toObject();
        return QJsonObject{};
    };
    Require(read("ubpy").isEmpty() && !read("uhpm").isEmpty(), "only fields with a value by default");
    request.insert("include_unset", true);
    Require(!read("ubpx").isEmpty() && !read("uhpm").isEmpty(), "everything the object can use");
    Require(f.Invoke("objects_text", request).value("text").toString().contains("(ubpy) = 0"), "the text form too");
    request.insert("include_unset", "yes");
    Require(!f.Invoke("objects_get", request).value("ok").toBool(), "the switch is a boolean");
    request.remove("include_unset"); request.insert("fields", QJsonArray{"ubpy"});
    const auto row = read("ubpy");
    Require(row.value("value_source") == "unset" && row.value("value").toInt(-1) == 0 && row.value("editable").toBool(), "a field asked for by name");
    Require(f.Invoke("objects_text", request).value("text").toString().contains("(ubpy) = 0"), "a named field is answered in the text form");
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", row.value("field")}, {"value", 2}}});
    Require(f.Invoke("objects_set_fields", request).value("ok").toBool() && f.commits == 1, "its address can be written");
}
// 范围以外的数值要明确说明才写；填负数会出问题的字段事先写着后果，写完再提醒一次。
void NumbersBeyondTheRange() {
    Fixture f;
    auto request = f.Request(ObjectType::Ability); request.insert("id", "A001"); request.insert("fields", QJsonArray{"Hwe2"});
    const auto read = f.Invoke("objects_get", request);
    const auto field = read.value("fields").toArray().first().toObject();
    Require(field.value("negative_value").toString().contains(QStringLiteral("崩溃")) && !read.contains("ydwe_tip"), "a dangerous field says so beforehand");
    f.host.tip = [](const ObjectKey& key) { return key.rawcode == "A001" ? std::string("工具目录里的说明") : std::string{}; };
    Require(f.Invoke("objects_get", request).value("ydwe_tip") == QStringLiteral("工具目录里的说明"), "the tip of the author's tool folder is passed on");
    request = f.Request(ObjectType::Ability, true); request.insert("id", "A001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "Hwe2"}, {"level", 1}, {"value", -1}}});
    const auto refused = f.Invoke("objects_set_fields", request);
    Require(Code(refused) == "OBJECT_VALUE_OUT_OF_RANGE" && f.commits == 0
        && refused.value("diagnostics").toArray().first().toObject().value("message").toString().contains("allow_out_of_range"), "outside the range nothing is written by itself");
    request.insert("allow_out_of_range", true);
    const auto written = f.Invoke("objects_set_fields", request);
    Require(written.value("ok").toBool() && f.commits == 1 && written.value("notes").toArray().size() == 1
        && written.value("notes").toArray().first().toString().contains(QStringLiteral("召唤数量（等级 1） = -1")), "a requested value is written with a reminder");
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001"); request.insert("allow_out_of_range", true);
    request.insert("text", QStringLiteral("(uhpm) = -10"));
    const auto text = f.Invoke("objects_apply_text", request);
    Require(text.value("ok").toBool() && f.commits == 2 && !text.contains("notes"), "the text form takes the same switch");
    request.insert("allow_out_of_range", "yes");
    Require(!f.Invoke("objects_apply_text", request).value("ok").toBool(), "the switch is a boolean");
    // 开关写在某一项里也算数，只管那一项。
    request = f.Request(ObjectType::Ability, true); request.insert("id", "A001");
    const QJsonObject open{{"field", "Hwe2"}, {"level", 2}, {"value", 30}, {"allow_out_of_range", true}};
    request.insert("changes", QJsonArray{open, QJsonObject{{"field", "Hwe2"}, {"level", 1}, {"value", 30}}});
    Require(Code(f.Invoke("objects_set_fields", request)) == "OBJECT_VALUE_OUT_OF_RANGE" && f.commits == 2, "one item does not open the others");
    request.insert("changes", QJsonArray{open});
    Require(f.Invoke("objects_set_fields", request).value("ok").toBool() && f.commits == 3, "the switch works inside the item as well");
}
// 藏图标的写法：X 填 0、Y 填 -11，两个写入口都直接收。只写一半的说清楚缺什么；放行写进去的，写完再提醒会崩溃。
void ButtonsAreHiddenByBothFields() {
    Fixture f;
    const auto set = [&f](const QJsonArray& changes) {
        auto request = f.Request(ObjectType::Ability, true); request.insert("id", "A001"); request.insert("changes", changes);
        return f.Invoke("objects_set_fields", request);
    };
    const auto text = [&f](const QString& lines) {
        auto request = f.Request(ObjectType::Ability, true); request.insert("id", "A001"); request.insert("text", lines);
        return f.Invoke("objects_apply_text", request);
    };
    const auto at = [](const char* name, int value) { return QJsonObject{{"field", name}, {"value", value}}; };
    const auto problems = [](const QJsonObject& result) {
        QStringList lines;
        for (const auto& one : result.value("diagnostics").toArray()) lines.append(one.toObject().value("message").toString());
        return lines;
    };
    const auto half = set({at("abpy", -11)});
    Require(Code(half) == "OBJECT_VALUE_OUT_OF_RANGE" && f.commits == 0 && problems(half).join('\n').contains(QStringLiteral("X = 2、Y = -11"))
        && problems(half).join('\n').contains(QStringLiteral("两个一起填")), "the row alone is refused and says what is missing");
    const auto hidden = set({at("abpx", 0), at("abpy", -11)});
    const auto notes = hidden.value("notes").toArray();
    Require(hidden.value("ok").toBool() && f.commits == 1 && notes.size() == 1 && notes.first().toString().contains(QStringLiteral("关闭"))
        && notes.first().toString().contains(QStringLiteral("X = 3、Y = 1")), "a hidden button is written at once, with a word about the other pair");
    auto request = f.Request(ObjectType::Ability); request.insert("id", "A001"); request.insert("fields", QJsonArray{"abpx", "abpy"});
    const auto fields = f.Invoke("objects_get", request).value("fields").toArray();
    Require(fields.size() == 2, "both halves are read");
    for (const auto& field : fields)
        Require(field.toObject().value("negative_value").toString().contains(QStringLiteral("X 填 0、Y 填 -11")), "both fields tell how to hide a button");
    const auto rest = text(QStringLiteral("(aubx) = 0\n(auby) = -11\n(arpx) = 0\n(arpy) = -11"));
    Require(rest.value("ok").toBool() && f.commits == 2 && !rest.contains("notes"), "the text form as well; with everything hidden there is nothing left to say");
    // 整段被拒时逐行复核：按钮位置的两行一起看，单独一行不成立不算它错。
    const auto located = problems(text(QStringLiteral("(abpx) = 3\n(abpy) = 2\n(Hwe2:1) = 99")));
    Require(located.size() == 1 && located.front().startsWith(QStringLiteral("第 3 行")) && located.front().contains(QStringLiteral("1 到 24")) && f.commits == 2,
        "the pair is not blamed for another line");
    const auto moved = problems(text(QStringLiteral("(Hwe2:1) = 3\n(abpx) = 3")));
    Require(moved.size() == 1 && moved.front().startsWith(QStringLiteral("第 2 行")) && moved.front().contains(QStringLiteral("X = 3、Y = -11")) && f.commits == 2,
        "moving a hidden button sideways is located by line");
    auto open = at("abpx", 3); open.insert("allow_out_of_range", true);
    const auto forced = set({open});
    Require(forced.value("ok").toBool() && f.commits == 3 && forced.value("notes").toArray().size() == 1
        && forced.value("notes").toArray().first().toString().contains(QStringLiteral("崩溃")), "a requested place that crashes the game is written with a reminder");
    Require(!set({at("abpy", 0)}).contains("notes") && f.commits == 4, "back in the panel there is nothing to say");
}
// 说明存成字符串表引用时，原文连颜色代码和换行一起给出；改写后颜色全没了会提醒。
void TextKeepsItsColourCodes() {
    const MapArchiveMember table{"war3map.wts", Tests::ObjectBytes("STRING 7\r\n{\r\n|cffffcc00红剑|r\r\n第二行 \"引号\"\r\n}\r\n")};
    const auto map = MapDocument::FromMembers(std::span(&table, 1));
    Fixture f;
    f.host.context = [&](ObjectType type) {
        auto context = f.objects.Context(type); context.nameMap = &map;
        return Result<ObjectCommandContext>::Success(context);
    };
    const auto write = [&](const QString& value) {
        auto request = f.Request(ObjectType::Unit, true); request.insert("id", "u001");
        request.insert("changes", QJsonArray{QJsonObject{{"field", "unam"}, {"value", value}}});
        return f.Invoke("objects_set_fields", request);
    };
    Require(write("TRIGSTR_007").value("ok").toBool(), "reference stored as is");
    auto request = f.Request(ObjectType::Unit); request.insert("id", "u001"); request.insert("fields", QJsonArray{"unam"});
    const auto row = f.Invoke("objects_get", request).value("fields").toArray().first().toObject();
    Require(row.value("value") == "TRIGSTR_007" && row.value("display_value").toString().startsWith(QStringLiteral("|cffffcc00红剑|r"))
        && row.value("display_value").toString().contains(QStringLiteral("\n第二行")), "the original text keeps colour codes and line breaks");
    const auto text = f.Invoke("objects_text", request).value("text").toString();
    Require(text.contains(QStringLiteral("(unam) = \"TRIGSTR_007\"  // \"|cffffcc00红剑|r")) && text.contains(QStringLiteral("第二行 \\\"引号\\\"\""))
        && text.count(QLatin1Char('\n')) == 1, "the compact text quotes the original on the same line");
    const auto plain = write(QStringLiteral("蓝剑"));
    Require(plain.value("ok").toBool() && plain.value("notes").toArray().size() == 1
        && plain.value("notes").toArray().first().toString().contains("|cffffcc00"), "losing every colour code is pointed out");
    Require(!write(QStringLiteral("|cff00ccff蓝剑|r")).contains("notes"), "a coloured text needs no reminder");
    Require(!write(QStringLiteral("|cff00ccff绿剑|r")).contains("notes"), "nor does another wording");
}
// 有些客户端把可选参数也当必填，没有值时填 null：里外几层都按没写处理；必填的照旧说出来。
void EmptyOptionalsCountAsMissing() {
    Fixture f;
    auto request = f.Request(ObjectType::Unit); request.insert("id", "u001"); request.insert("page", QJsonObject{{"limit", 5}});
    const auto plain = f.Invoke("objects_get", request);
    Require(plain.value("ok").toBool() && plain.value("fields").toArray().size() == 5, "a plain request");
    request.insert("page", QJsonObject{{"limit", 5}, {"offset", QJsonValue::Null}});
    for (const auto* name : {"fields", "include_unset"}) request.insert(QString::fromLatin1(name), QJsonValue::Null);
    Require(f.Invoke("objects_get", request) == plain, "empty optional arguments change nothing");
    request.insert("page", QJsonValue::Null);
    Require(f.Invoke("objects_get", request).value("ok").toBool(), "an empty object of optional arguments is left out as a whole");
    request.insert("kind", QJsonValue::Null);
    Require(f.Invoke("objects_get", request).value("rpc_error").toObject().value("message").toString()
        == QStringLiteral("arguments.kind must be a string"), "a required one is still asked for");
    request = f.Request(ObjectType::Unit, true); request.insert("id", "u001"); request.insert("allow_out_of_range", QJsonValue::Null);
    const auto change = [](const QJsonValue& value) {
        return QJsonArray{QJsonObject{{"field", "uhpm"}, {"level", QJsonValue::Null}, {"variation", QJsonValue::Null},
            {"allow_out_of_range", QJsonValue::Null}, {"value", value}}};
    };
    request.insert("changes", change(QJsonValue::Null));
    Require(!f.Invoke("objects_set_fields", request).value("ok").toBool() && f.commits == 0, "an empty value is not a value");
    request.insert("changes", change(321));
    Require(f.Invoke("objects_set_fields", request).value("ok").toBool() && f.commits == 1, "inside a list as well");
}
void PolicyAndDeletionCoverage() {
    Fixture f;
    auto request = f.Request(ObjectType::Unit, true); request.insert("base_id", "u001"); request.insert("new_id", "U001");
    ToolPolicy policy; policy.allowEdit = false; f.server.SetToolPolicy(policy);
    Require(!f.Invoke("objects_create", request).value("ok").toBool() && f.commits == 0, "read-only refuses at dispatcher before command");
    Require(f.Invoke("objects_list", f.Request(ObjectType::Unit)).value("ok").toBool(), "read-only query remains available");
    f.server.SetToolPolicy({}); Require(f.Invoke("objects_create", request).value("ok").toBool(), "edit permission restored");
    request = f.Request(ObjectType::Unit, true); request.insert("id", "U001");
    const auto removed = f.Invoke("objects_delete", request);
    Require(!removed.value("ok").toBool() && Code(removed) == "OBJECT_DELETE_REFERENCED", "referenced object delete refuses");
    const auto audit = removed.value("reference_audit").toObject();
    Require(audit.value("definite_references").toArray().size() == 1 && audit.value("coverage").toArray()[0].toObject().value("state") == "partial" && !audit.value("complete").toBool(), "deletion returns exact location and partial coverage");
    Require(f.objects.documents[0]->FindObject({ObjectType::Unit, "U001"}) != nullptr && f.commits == 1, "deletion does not change state");
    Require(f.asks == 0, "an object in use is not offered to the author");
}
// 没有确定的引用：工具自己从不删，把查到的交给宿主去问作者。一次可以给几个，有一个不能删就整批不问。
void DeletionIsLeftToTheAuthor() {
    Fixture f;
    for (const char* id : {"U001", "U002", "U003"}) {
        auto request = f.Request(ObjectType::Unit, true); request.insert("base_id", "u001"); request.insert("new_id", id);
        Require(f.Invoke("objects_create", request).value("ok").toBool(), "objects to delete");
    }
    f.unclear = {"U001", "U002"};
    const auto remove = [&](const QJsonObject& which) {
        auto request = f.Request(ObjectType::Unit, true);
        for (auto it = which.begin(); it != which.end(); ++it) request.insert(it.key(), it.value());
        return f.Invoke("objects_delete", request);
    };
    const auto one = remove({{"id", "U001"}});
    Require(Code(one) == kObjectDeletionNeedsAuthor && f.asks == 1 && f.asked.size() == 1 && f.asked[0].subject.rawcode == "U001", "one object is offered");
    const auto audit = one.value("reference_audit").toObject();
    Require(audit.value("possible_references").toArray().size() == 128 && audit.value("possible_count") == "200" && audit.value("truncated").toBool(), "what was found is listed");
    const auto both = remove({{"ids", QJsonArray{"U001", "U002", "U001"}}});
    const auto audits = both.value("reference_audits").toArray();
    Require(Code(both) == kObjectDeletionNeedsAuthor && f.asks == 2 && f.asked.size() == 2 && audits.size() == 2, "several are offered together, each one once");
    Require(f.together == 2, "the search knows that they go together");
    Require(audits[1].toObject().value("id") == "U002" && audits[1].toObject().value("possible_references").toArray().size() == 64
        && audits[1].toObject().value("truncated").toBool() && !both.contains("reference_audit"), "each with its own list");
    const auto mixed = remove({{"ids", QJsonArray{"U001", "U003", "U009"}}});
    Require(!mixed.value("ok").toBool() && f.asks == 2 && mixed.value("reference_audits").toArray().size() == 3, "one of them in use: nothing is offered");
    const auto reasons = mixed.value("diagnostics").toArray();
    Require(reasons.size() == 2 && reasons[0].toObject().value("code") == "OBJECT_DELETE_REFERENCED"
        && reasons[1].toObject().value("code") == "OBJECT_NOT_IN_MAP", "only the ones in the way are named");
    Require(Code(remove({})) == "OBJECT_ARGUMENT_REQUIRED" && Code(remove({{"id", "U001"}, {"ids", QJsonArray{"U002"}}})) == "OBJECT_ARGUMENT_REQUIRED", "one of the two ways");
    Require(Code(remove({{"id", "U001"}, {"ids", QJsonArray{}}})) == kObjectDeletionNeedsAuthor && f.asks == 3, "an empty list counts as left out");
    QJsonArray many; for (int i = 0; i < 33; ++i) many.append(QStringLiteral("U0%1").arg(i + 10));
    Require(Code(remove({{"ids", many}})) == "OBJECT_DELETE_TOO_MANY" && f.asks == 3, "a bounded list");
    f.host.needsAuthor = {};
    Require(Code(remove({{"id", "U001"}})) == kObjectDeletionNeedsAuthor, "without anyone to ask the answer is the same");
    Require(f.commits == 3 && f.objects.documents[0]->FindObject({ObjectType::Unit, "U001"}), "nothing was deleted");
}
// 填的值本身有要留意的：读的时候写着，改成它的时候再说一次。
void ValuesThatNeedCareSaySo() {
    Fixture f;
    auto request = f.Request(ObjectType::Upgrade); request.insert("id", "R001"); request.insert("fields", QJsonArray{"gef1"});
    const auto read = f.Invoke("objects_get", request).value("fields").toArray().first().toObject();
    Require(read.value("value") == "rhpx" && read.value("note").toString().contains(QStringLiteral("设置生命上限")), "the stock value already says so");
    const auto write = [&](const char* value) {
        request = f.Request(ObjectType::Upgrade, true); request.insert("id", "R001");
        request.insert("changes", QJsonArray{QJsonObject{{"field", "gef1"}, {"value", value}}});
        const auto written = f.Invoke("objects_set_fields", request);
        Require(written.value("ok").toBool(), "the effect is an ordinary value");
        return QJsonDocument(written.value("notes").toArray()).toJson();
    };
    Require(!write("rarm").contains("设置生命上限"), "another effect has nothing to say");
    Require(write("rhpo").contains("设置生命上限"), "choosing the effect says so again");
}
void QueriedScalarAddressesRemainWritable() {
    Fixture f;
    for (const auto& kind : Tests::ObjectCommandsFixture::kinds) {
        auto request = f.Request(kind.type); request.insert("id", kind.base); request.insert("fields", QJsonArray{kind.nameField});
        const auto queried = f.Invoke("objects_get", request);
        Require(queried.value("ok").toBool() && queried.value("fields").toArray().size() == 1, "scalar read returned exact field");
        const auto field = queried.value("fields").toArray().first().toObject();
        const bool levelled = kind.type == ObjectType::Upgrade; // 科技的名字每一级各有一个
        Require(field.contains("level") == levelled && !field.contains("variation"), "scalar address omits implicit native zero indices");
        QJsonObject change{{"field", field.value("field")}, {"value", "按查询地址修改"}};
        if (levelled) change.insert("level", field.value("level"));
        request = f.Request(kind.type, true); request.insert("id", kind.base); request.insert("changes", QJsonArray{change});
        const auto edited = f.Invoke("objects_set_fields", request);
        Require(edited.value("ok").toBool(), "scalar field can be written using queried address");
        const auto after = edited.value("changes").toObject().value("items").toArray().first().toObject().value("after").toObject();
        for (const auto& value : after.value("fields").toArray()) {
            const auto row = value.toObject();
            if (row.value("field") == kind.nameField) Require(row.contains("level") == levelled && !row.contains("variation"), "change snapshots omit scalar zero indices too");
        }
    }
    auto request = f.Request(ObjectType::Ability); request.insert("id", "A001"); request.insert("fields", QJsonArray{"adat"});
    const auto levels = f.Invoke("objects_get", request).value("fields").toArray();
    Require(levels.size() == 2 && levels[0].toObject().value("level").toInt() == 1 && levels[1].toObject().value("level").toInt() == 2, "repeated field exposes positive exact levels");
    request = f.Request(ObjectType::Ability, true); request.insert("id", "A001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "adat"}, {"level", 0}, {"value", 50}}});
    Require(Code(f.Invoke("objects_set_fields", request)) == "OBJECT_FIELD_ADDRESS_INVALID", "repeated zero level remains rejected");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "adat"}, {"level", 2}, {"value", 50}}});
    const auto edited = f.Invoke("objects_set_fields", request);
    Require(edited.value("ok").toBool(), "positive repeated level still writable");
    const auto change = edited.value("changes").toObject().value("items").toArray().first().toObject();
    Require(change.value("level").toInt() == 2 && change.value("before").toInt() == 20 && change.value("after").toInt() == 50, "repeated changes expose actual inherited before value and positive level");
}
}
int main() {
    try { SevenKindsAndSharedSchemas(); NamesAsTheEditorShowsThem(); SetOptionsRevisionAndAtomicity(); CompactTextTools(); FieldsWithoutAValue(); NumbersBeyondTheRange(); ButtonsAreHiddenByBothFields(); TextKeepsItsColourCodes(); EmptyOptionalsCountAsMissing(); PolicyAndDeletionCoverage(); DeletionIsLeftToTheAuthor(); ValuesThatNeedCareSaySo(); QueriedScalarAddressesRemainWritable();
        std::cout << "McpObjectTools tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << "McpObjectTools test failure: " << error.what() << '\n'; return 1; }
}
