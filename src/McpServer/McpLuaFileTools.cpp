#include "McpLuaFileTools.h"
#include "../QtCommon/ApplicationPaths.h"
#include "McpToolInternal.h"
#include "War3MapCore/ApplicationPaths.h"
#include "War3MapCore/Services/ExternalDependencies.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace War3Map::Mcp {
namespace {
constexpr qsizetype kMaxLuaText = 2 * 1024 * 1024;
constexpr int kMaxLuaPageIndex = 2147483647;
constexpr int kMaxLuaPageLimit = 256;
constexpr int kMaxImportFiles = 32;
constexpr int kMaxImportRemoveFiles = 512;
constexpr int kMaxLuaDeleteFiles = 256;
bool ValidPageNumber(const QJsonValue& value, int minimum, int maximum) {
    if (!value.isDouble()) return false;
    const auto number = value.toDouble();
    return std::isfinite(number) && number >= minimum && number <= maximum && std::floor(number) == number;
}
QJsonObject Identity() {
    return {{"project_identity", QJsonObject{{"type", "string"}, {"maxLength", 128}}},
        {"expected_revision", QJsonObject{{"type", "string"}, {"pattern", "^(0|[1-9][0-9]*)$"}, {"maxLength", 20}}}};
}
bool ValidPath(const QJsonValue& value) {
    if (!value.isString()) return false;
    const auto path = value.toString();
    if (path.isEmpty() || path.size() > 260 || path.contains(QChar::Null) || !path.endsWith(QStringLiteral(".lua"), Qt::CaseInsensitive))
        return false;
    // 地图内相对路径：不允许盘符、开头分隔符或 .. 段。
    if (path.contains(QLatin1Char(':')) || path.startsWith(QLatin1Char('\\')) || path.startsWith(QLatin1Char('/'))) return false;
    for (const auto& part : path.split(QRegularExpression(QStringLiteral("[\\\\/]")))) if (part == QStringLiteral("..")) return false;
    return true;
}
// 导入目标：地图内相对路径；Lua 文件走 lua_file_write，以便检查语法和进入 Lua 草稿规则。
bool ValidImportTarget(const QJsonValue& value) {
    if (!value.isString()) return false;
    const auto path = value.toString();
    if (path.isEmpty() || path.size() > 260 || path.contains(QChar::Null) || path.endsWith(QStringLiteral(".lua"), Qt::CaseInsensitive))
        return false;
    if (path.contains(QLatin1Char(':')) || path.startsWith(QLatin1Char('\\')) || path.startsWith(QLatin1Char('/'))) return false;
    for (const auto& part : path.split(QRegularExpression(QStringLiteral("[\\\\/]")))) if (part == QStringLiteral("..")) return false;
    return true;
}
bool ValidDiskPath(const QJsonValue& value) {
    if (!value.isString()) return false;
    const auto path = value.toString();
    // 本机绝对路径：盘符或 UNC 开头。
    return !path.isEmpty() && path.size() <= 1024 && !path.contains(QChar::Null)
        && (QRegularExpression(QStringLiteral("^[A-Za-z]:[\\\\/]")).match(path).hasMatch() || path.startsWith(QStringLiteral("\\\\")));
}
} // namespace

std::vector<ToolDefinition> LuaFileToolDefinitions() {
    std::vector<ToolDefinition> result;
    const auto add = [&](const char* name, const char* description, ToolPermission permission, QJsonObject extra, QStringList required) {
        ToolDefinition tool; tool.name = name; tool.description = description; tool.permission = permission;
        auto properties = Identity();
        for (auto it = extra.begin(); it != extra.end(); ++it) properties.insert(it.key(), it.value());
        required.prepend("expected_revision"); required.prepend("project_identity");
        tool.inputSchema = BasicSchema(properties, QJsonArray::fromStringList(required));
        tool.maxRequestIdBytes = 128;
        tool.maxResponseBytes = std::strcmp(name, "lua_file_read") == 0 ? 3 * 1024 * 1024
            : std::strncmp(name, "lua_folder_", 11) == 0 ? 2 * 1024 * 1024
            : (std::strcmp(name, "imports_remove") == 0 || std::strcmp(name, "lua_files_delete") == 0) ? 512 * 1024 : 64 * 1024;
        result.push_back(std::move(tool));
    };
    const QJsonObject path{{"type", "string"}, {"maxLength", 260}};
    add("lua_files_list", "分页列出地图里的 Lua 文件、状态和大小；默认每页64项，按next_offset继续，超预算时保持offset并缩小limit", ToolPermission::Query,
        {{"offset", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", kMaxLuaPageIndex}, {"default", 0}}},
            {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxLuaPageLimit}, {"default", 64}}}}, {});
    add("lua_file_read", "读取一个地图 Lua 文件的正文和字节身份（sha256）", ToolPermission::Query, {{"path", path}}, {"path"});
    add("lua_file_write", "写当前来源的Lua；关联时直接写文件夹且不进地图撤销，否则作为地图资源事务。替换须给出读取时sha256", ToolPermission::Edit,
        {{"path", path}, {"text", QJsonObject{{"type", "string"}, {"maxLength", kMaxLuaText}}},
            {"expected_sha256", QJsonObject{{"type", "string"}, {"pattern", "^[0-9a-f]{64}$"}}}}, {"path", "text"});
    add("lua_files_delete", "批量删除地图里的 Lua 文件（未关联外部文件夹时整批进入资源撤销栈，保存地图时生效；关联外部文件夹时逐项核对 SHA 后放进系统回收站，不进撤销）；一次1..256个。"
        "删除前按当前内容查找引用（路径，还有 require 和 exec-lua 里的模块名；同批待删文件自身不计为存活引用），找到则拒绝（LUA_FILES_DELETE_REFERENCED），确认要删时传 allow_referenced=true；dry_run=true 只预检不删除。"
        "外部文件夹所在磁盘没有回收站时返回 RECYCLE_BIN_UNAVAILABLE 且不删除，确认要永久删除时传 permanent=true",
        ToolPermission::Edit,
        {{"paths", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", kMaxLuaDeleteFiles}, {"items", path}}},
            {"allow_referenced", QJsonObject{{"type", "boolean"}, {"default", false}}},
            {"dry_run", QJsonObject{{"type", "boolean"}, {"default", false}}},
            {"permanent", QJsonObject{{"type", "boolean"}, {"default", false}}}}, {"paths"});
    const QJsonObject folderPath{{"type", "string"}, {"maxLength", 4096}};
    add("lua_folder_review", "审阅外部Lua文件夹与当前地图的差异，不改文件；返回文件夹SHA和三类路径，链接和点目录不导入", ToolPermission::Query,
        {{"folder_path", folderPath}}, {"folder_path"});
    add("lua_folder_link", "按审阅SHA及明确的folder/map/cancel选择关联Lua文件夹；空目录导出地图Lua。关联可撤销，外部写盘不进入地图撤销", ToolPermission::External,
        {{"folder_path", folderPath}, {"expected_folder_sha256", QJsonObject{{"type", "string"}, {"pattern", "^[0-9a-f]{64}$"}}},
            {"choice", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"folder", "map", "cancel"}}}}}, {"folder_path", "expected_folder_sha256", "choice"});
    add("lua_folder_unlink", "取消Lua文件夹关联，进入地图撤销栈，不删除外部文件", ToolPermission::Edit, {}, {});
    add("lua_folder_reconnect", "重新读取现有关联及外部Lua文件；缺目录回退地图，保留关联", ToolPermission::Query, {}, {});
    add("imports_add", "把本机文件导入地图（模型、贴图、声音等），进入资源撤销栈，保存地图时写入；"
        "一次1..32个，单个不超过64 MiB。地图里已有同路径文件时须 replace_existing=true。Lua 文件请用 lua_file_write", ToolPermission::Edit,
        {{"files", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", kMaxImportFiles},
            {"items", BasicSchema({{"disk_path", QJsonObject{{"type", "string"}, {"maxLength", 1024},
                    {"description", "本机文件的绝对路径"}}},
                {"archive_path", QJsonObject{{"type", "string"}, {"maxLength", 260},
                    {"description", "地图内路径，例如 war3mapImported\\hero.mdx"}}}}, {"disk_path", "archive_path"})}}},
            {"replace_existing", QJsonObject{{"type", "boolean"}, {"default", false}}}}, {"files"});
    add("imports_remove", "批量删除地图里的导入文件或尚未保存的待导入文件，整批进入资源撤销栈，保存地图时生效；一次1..512个。"
        "删除前按当前内容（含未保存修改）在脚本、触发器、物编、地图数据、模型和 UI 文本里按字符串查找路径，找到就拒绝"
        "（IMPORTS_REMOVE_REFERENCED，并列出位置），确认要删时传 allow_referenced=true；找不到不等于没有引用，"
        "动态拼接的路径查不出，读不到的来源列在 unread_sources。暂停图标、头像和装饰物各种变化的模型没有人直接写，"
        "按游戏跟着找的那个文件查，via 是它；代替游戏自带文件的也拒绝（replaces_game_file）。地图数据文件和 Lua 文件不在本工具范围（Lua 批量删除请用 lua_files_delete）", ToolPermission::Edit,
        {{"archive_paths", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", kMaxImportRemoveFiles},
            {"items", QJsonObject{{"type", "string"}, {"maxLength", 260}}}}},
            {"allow_referenced", QJsonObject{{"type", "boolean"}, {"default", false}}}}, {"archive_paths"});
    // 作者自己开的那一局和助手的后台测试可以同时开着，读结果、截图、结束时要说得清是哪一局。
    const QJsonObject which{{"type", "boolean"}, {"description", "说的是哪一局：true 是屏幕上的，false 是后台的。不带时是你最近开的那一局；你没开过时是作者自己开的"}};
    add("map_test_start", "用当前编辑内容启动单人测试（与界面“测试”相同，独立副本，不改原图）。"
        "默认看不见：游戏窗口留在桌面上隐身照常绘制（不弹出、不抢焦点、不收键鼠、不出声），能用 map_test_capture 截图；"
        "支持 1.22 到 1.27 的魔兽，别的版本只能用 visible。visible 为 true 才在屏幕上显示。"
        "作者自己的测试开着时，后台照样能另开一局；用了 Lua 的地图一次只能开一局。"
        "JASS 地图可带 scenario：一段紧凑 T 动作，只编进测试副本，游戏开始 start_seconds 秒后运行一次；"
        "在场景里摆单位、下命令、等待，用 Preload(文本) 记录一行，以“通过”“失败”开头的行计为断言；"
        "结束时记录 reads 列出的全局变量（整数、实数、文字、布尔）。场景只用自然 T。用 map_test_result 读回结果", ToolPermission::External,
        {{"scenario", QJsonObject{{"type", "string"}, {"maxLength", 65536}}},
            {"reads", QJsonObject{{"type", "array"}, {"maxItems", 32}, {"items", QJsonObject{{"type", "string"}, {"maxLength", 160}}}}},
            {"start_seconds", QJsonObject{{"type", "number"}, {"minimum", 0}, {"maximum", 600}, {"default", 1}}},
            {"visible", QJsonObject{{"type", "boolean"}, {"default", false}}},
            {"lua_delete_sha256", QJsonObject{{"type", "string"}, {"pattern", "^[0-9a-f]{64}$"}}}}, {});
    add("map_test_result", "读回本次测试场景写出的结果：记录行、断言通过/失败数、读取的变量、是否已开始与执行完"
        "（游戏写入的资源路径只给 loaded_files 个数）；场景开始前每 2 秒给测试游戏发空格越过“按任意键继续”；"
        "未执行完时在 wait_ms 内等待。游戏不是正常退出、或者弹过提示框时带 game_ended：crashed 为 true 是出错退出，message 写着错在哪、出错报告在哪个文件、提示框说了什么（看不见的测试里提示框不显示，当场按掉）。另返回本次运行库只读证据（会话/地图/进程/VM身份、载入、握手、超时或身份拒绝及时间）；没有场景时也可查询运行库证据。"
        "warvk_live_link 是作者测试或只准备的联动测试的 WarVK 联动状态（未开启时 enabled 为 false；sent_camera 是编辑器交给客户端发出的最后一个视口镜头，game_camera 是游戏回传的实际镜头与 view/projection 矩阵）", ToolPermission::External,
        {{"wait_ms", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 600000}, {"default", 30000}}}, {"visible", which}}, {});
    add("map_test_capture", "截取本次测试游戏的当前画面，存为 PNG 并返回路径与截取方式。由游戏自己截图（看不见的测试也能截）；"
        "取不到时截窗口（被遮挡也可，不能最小化）；游戏没绘制出画面时失败并给原因。"
        "frames 大于 1 时连拍：按 interval_ms 间隔连取多帧窗口画面，返回每帧路径和相对第一帧的毫秒数，用来看飞行中的投射物和播放中的特效",
        ToolPermission::External,
        {{"frames", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 16}, {"default", 1}}},
            {"interval_ms", QJsonObject{{"type", "integer"}, {"minimum", 20}, {"maximum", 2000}, {"default", 100}}}, {"visible", which}}, {});
    add("map_test_stop", "结束你用 map_test_start 开的测试游戏（只结束那一局的进程）。作者自己开的那一局不会动；作者要求结束它时带 visible: true",
        ToolPermission::External, {{"visible", which}}, {});
    add("map_test_eval", "在运行中的测试游戏里执行一段紧凑 T 动作并读回全局变量（仅 Lua 地图且开热重载）；不改地图",
        ToolPermission::External,
        {{"actions", QJsonObject{{"type", "string"}, {"maxLength", 65536}}},
            {"reads", QJsonObject{{"type", "array"}, {"maxItems", 32}, {"items", QJsonObject{{"type", "string"}, {"maxLength", 160}}}}},
            {"wait_ms", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 60000}, {"default", 10000}}}}, {"actions"});
    return result;
}

QJsonObject InvokeLuaFileTool(const QString& name, const QJsonObject& args, const LuaFileToolHost& host) {
    QStringList allowed{"project_identity", "expected_revision"};
    if (name == "lua_files_list") allowed << "offset" << "limit";
    else if (name == "lua_folder_review") allowed << "folder_path";
    else if (name == "lua_folder_link") allowed << "folder_path" << "expected_folder_sha256" << "choice";
    else if (name == "lua_folder_unlink" || name == "lua_folder_reconnect") {}
    else if (name == "lua_file_read") allowed << "path";
    else if (name == "lua_file_write") allowed << "path" << "text" << "expected_sha256";
    else if (name == "lua_files_delete") allowed << "paths" << "allow_referenced" << "dry_run" << "permanent";
    else if (name == "imports_add") allowed << "files" << "replace_existing";
    else if (name == "imports_remove") allowed << "archive_paths" << "allow_referenced";
    else if (name == "map_test_eval") allowed << "actions" << "reads" << "wait_ms";
    else if (name == "map_test_start") allowed << "scenario" << "reads" << "start_seconds" << "visible" << "lua_delete_sha256";
    else if (name == "map_test_result") allowed << "wait_ms" << "visible";
    else if (name == "map_test_capture") allowed << "frames" << "interval_ms" << "visible";
    else if (name == "map_test_stop") allowed << "visible";
    else if (name != "lua_files_list")
        return Failure("LUA_FILE_TOOL_UNKNOWN", "未知 Lua 文件工具。");
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key())) return Failure("LUA_FILE_ARGUMENT_INVALID", "不接受的参数：" + it.key().toStdString());
    const auto identity = args.value("project_identity");
    if (name == "lua_folder_review" || name == "lua_folder_link") {
        const auto path = args.value("folder_path");
        if (!path.isString() || path.toString().isEmpty() || path.toString().size() > 4096 || path.toString().contains(QChar::Null))
            return Failure("LUA_FOLDER_ARGUMENT", "folder_path须为非空本机目录。");
        if (name == "lua_folder_link" && (!QStringList{"folder", "map", "cancel"}.contains(args.value("choice").toString())
            || !QRegularExpression("^[0-9a-f]{64}$").match(args.value("expected_folder_sha256").toString()).hasMatch()))
            return Failure("LUA_FOLDER_ARGUMENT", "须给出审阅得到的文件夹SHA及明确选择。");
    }
    if (!identity.isString() || identity.toString().isEmpty() || identity.toString().size() > 128
        || identity.toString().contains(QChar::Null) || !ParseUnsignedId(args, "expected_revision", true).Succeeded())
        return Failure("LUA_FILE_ARGUMENT_INVALID", "需要当前工程身份和编辑修订。");
    if (allowed.contains("path") && !ValidPath(args.value("path")))
        return Failure("LUA_FILE_ARGUMENT_INVALID", "path 必须是地图内的相对 .lua 路径。");
    if (name == "lua_files_list"
        && ((args.contains("offset") && !ValidPageNumber(args.value("offset"), 0, kMaxLuaPageIndex))
            || (args.contains("limit") && !ValidPageNumber(args.value("limit"), 1, kMaxLuaPageLimit))))
        return Failure("LUA_FILE_ARGUMENT_INVALID", "offset 必须是0..2147483647的整数，limit 必须是1..256的整数。");
    if (name == "map_test_eval" || (name == "map_test_start" && (args.contains("scenario") || args.contains("reads")))) {
        const auto key = name == "map_test_eval" ? QStringLiteral("actions") : QStringLiteral("scenario");
        const auto actions = args.value(key);
        if (!actions.isString() || actions.toString().isEmpty() || actions.toString().size() > 65536 || actions.toString().contains(QChar::Null))
            return Failure("MAP_TEST_ARGUMENT_INVALID", key.toStdString() + " 必须是 1..65536 字符、不含空字符的紧凑 T 文本；当前 "
                + QString::number(actions.isString() ? actions.toString().size() : 0).toStdString() + " 字符。");
        if (args.contains("reads")) {
            const auto reads = args.value("reads");
            if (!reads.isArray() || reads.toArray().size() > 32) return Failure("MAP_TEST_ARGUMENT_INVALID", "reads 必须是最多32项的数组。");
            for (const auto& read : reads.toArray())
                if (!read.isString() || read.toString().isEmpty() || read.toString().size() > 160)
                    return Failure("MAP_TEST_ARGUMENT_INVALID", "reads 每项是变量名或 名字[下标]。");
        }
        if (args.contains("wait_ms") && !ValidPageNumber(args.value("wait_ms"), 0, 60000))
            return Failure("MAP_TEST_ARGUMENT_INVALID", "wait_ms 必须是0..60000的整数。");
    }
    if (name == "map_test_start" && args.contains("start_seconds")) {
        const auto start = args.value("start_seconds");
        if (!start.isDouble() || start.toDouble() < 0.0 || start.toDouble() > 600.0 || !args.contains("scenario"))
            return Failure("MAP_TEST_ARGUMENT_INVALID", "start_seconds 是 0..600 的秒数，只和 scenario 一起使用。");
    }
    if (args.contains("visible") && !args.value("visible").isBool())
        return Failure("MAP_TEST_ARGUMENT_INVALID", "visible 必须是 true 或 false。");
    if (name == "map_test_start" && args.contains("lua_delete_sha256")
        && (!args.value("lua_delete_sha256").isString()
            || !QRegularExpression("^[0-9a-f]{64}$").match(args.value("lua_delete_sha256").toString()).hasMatch()))
        return Failure("LUA_FOLDER_ARGUMENT", "lua_delete_sha256须为已审阅删除集合的64位小写SHA。");
    if (name == "map_test_result" && args.contains("wait_ms") && !ValidPageNumber(args.value("wait_ms"), 0, 600000))
        return Failure("MAP_TEST_ARGUMENT_INVALID", "wait_ms 必须是0..600000的整数。");
    if (name == "lua_file_write") {
        if (!args.value("text").isString() || args.value("text").toString().size() > kMaxLuaText || args.value("text").toString().contains(QChar::Null))
            return Failure("LUA_FILE_ARGUMENT_INVALID", "text 必须是不超过 2 MiB 的文本。");
        if (args.contains("expected_sha256")
            && !QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(args.value("expected_sha256").toString()).hasMatch())
            return Failure("LUA_FILE_ARGUMENT_INVALID", "expected_sha256 必须是 64 位小写十六进制。");
    }
    if (name == "imports_add") {
        const auto files = args.value("files");
        if (!files.isArray() || files.toArray().isEmpty() || files.toArray().size() > kMaxImportFiles)
            return Failure("IMPORTS_ADD_ARGUMENT_INVALID", "files 必须是1..32项的数组。");
        for (const auto& item : files.toArray()) {
            const auto file = item.toObject();
            if (!item.isObject() || file.size() != 2 || !ValidDiskPath(file.value("disk_path")) || !ValidImportTarget(file.value("archive_path")))
                return Failure("IMPORTS_ADD_ARGUMENT_INVALID",
                    "每项只能有 disk_path（本机绝对路径）和 archive_path（地图内相对路径，不能是 .lua）。");
        }
        if (args.contains("replace_existing") && !args.value("replace_existing").isBool())
            return Failure("IMPORTS_ADD_ARGUMENT_INVALID", "replace_existing 必须是 true 或 false。");
    }
    if (name == "lua_files_delete") {
        const auto paths = args.value("paths");
        if (!paths.isArray() || paths.toArray().isEmpty() || paths.toArray().size() > kMaxLuaDeleteFiles)
            return Failure("LUA_FILES_DELETE_ARGUMENT_INVALID", "paths 必须是1..256项的 .lua 路径数组。");
        for (const auto& item : paths.toArray())
            if (!ValidPath(item))
                return Failure("LUA_FILES_DELETE_ARGUMENT_INVALID", "paths 每项必须是地图内的相对 .lua 路径。");
        if (args.contains("allow_referenced") && !args.value("allow_referenced").isBool())
            return Failure("LUA_FILES_DELETE_ARGUMENT_INVALID", "allow_referenced 必须是 true 或 false。");
        if (args.contains("dry_run") && !args.value("dry_run").isBool())
            return Failure("LUA_FILES_DELETE_ARGUMENT_INVALID", "dry_run 必须是 true 或 false。");
        if (args.contains("permanent") && !args.value("permanent").isBool())
            return Failure("LUA_FILES_DELETE_ARGUMENT_INVALID", "permanent 必须是 true 或 false。");
    }
    if (name == "imports_remove") {
        const auto paths = args.value("archive_paths");
        if (!paths.isArray() || paths.toArray().isEmpty() || paths.toArray().size() > kMaxImportRemoveFiles)
            return Failure("IMPORTS_REMOVE_ARGUMENT_INVALID", "archive_paths 必须是1..512项的数组。");
        for (const auto& item : paths.toArray())
            if (!ValidImportTarget(item))
                return Failure("IMPORTS_REMOVE_ARGUMENT_INVALID", "每项必须是地图内相对路径，不能是 .lua。");
        if (args.contains("allow_referenced") && !args.value("allow_referenced").isBool())
            return Failure("IMPORTS_REMOVE_ARGUMENT_INVALID", "allow_referenced 必须是 true 或 false。");
    }
    if (!host.invoke) return Failure("LUA_FILE_NO_EDITOR",
        "此宿主没有打开的地图。请在编辑器中打开该地图，于“应用设置 → MCP 连接”启用服务，再连接编辑器的 MCP 端口调用本工具。");
    auto result = host.invoke(name, args);
    if (name == "lua_files_list" && result.value("ok").toBool()) {
        // MCP会把compact正文作为content[0].text再次JSON转义；给128B request id与外壳留512B。
        const auto inner = QJsonDocument(result).toJson(QJsonDocument::Compact);
        const auto encoded = QJsonDocument(QJsonArray{QString::fromUtf8(inner)}).toJson(QJsonDocument::Compact);
        if (encoded.size() - 2 > 64 * 1024 - 512)
            return Failure("LUA_FILES_RESPONSE_BUDGET", "该页未返回；保持offset并减小limit。limit=1仍失败表示单条元数据超预算。");
    }
    return result;
}

void RegisterLuaFileTools(McpServer& server) {
    ToolDefinition dependencies;
    dependencies.name = QStringLiteral("external_dependencies_status");
    dependencies.description = QStringLiteral("只读检查本机地图测试外部依赖目录及声明，不加载 DLL。");
    const auto number = [](int minimum, int maximum) {
        return QJsonObject{{"type", "integer"}, {"minimum", minimum}, {"maximum", maximum}};
    };
    dependencies.inputSchema = {{"type", "object"}, {"additionalProperties", false},
        {"properties", QJsonObject{{"offset", number(0, kMaxLuaPageIndex)}, {"limit", number(1, 128)}}}};
    dependencies.maxResponseBytes = 64 * 1024;
    dependencies.handler = [](const QJsonObject& args) {
        for (const auto& key : args.keys()) {
            if (key != "offset" && key != "limit") return Failure("EXTERNAL_DEPENDENCY_ARGUMENT", "只接受分页参数。");
            if (!ValidPageNumber(args.value(key), key == "offset" ? 0 : 1, key == "offset" ? kMaxLuaPageIndex : 128))
                return Failure("EXTERNAL_DEPENDENCY_ARGUMENT", "外部依赖状态分页参数超出范围。");
        }
        const auto offset = args.value("offset").toInt(0);
        const auto limit = args.value("limit").toInt(32);
        const auto configured = QtCommon::OpenEditorSettings().value(QString::fromLatin1(kExternalDependenciesSettingsKey)).toString().trimmed();
        const auto directory = Services::ExternalDependenciesDirectory(CurrentInstallationRoot(),
            std::filesystem::path(configured.toStdWString()));
        const auto status = Services::QueryExternalDependencies(directory);
        if (!status.Succeeded()) return Failure(status.diagnostics.front().code, status.diagnostics.front().message);
        const auto text = Services::ExternalDependenciesJson(*status.value);
        auto result = QJsonDocument::fromJson(QByteArray::fromStdString(text)).object();
        const auto providers = result.take("providers").toArray();
        const auto unknown = result.take("unrecognized_directories").toArray();
        const auto ignored = result.take("undescribed_dlls").toArray();
        QJsonArray rows;
        qint64 seen = 0;
        qsizetype bytes = 0;
        bool pageFull = false;
        const auto add = [&](QJsonObject row) {
            if (seen++ < offset || pageFull) return;
            const auto encoded = QJsonDocument(QJsonArray{QString::fromUtf8(QJsonDocument(row).toJson(QJsonDocument::Compact))})
                .toJson(QJsonDocument::Compact).size();
            if (rows.size() >= limit || bytes + encoded > 48 * 1024) {
                pageFull = true;
                return;
            }
            bytes += encoded;
            rows.append(std::move(row));
        };
        for (qint64 i = 0; i < providers.size(); ++i) {
            auto provider = providers[i].toObject();
            const auto modules = provider.take("modules").toArray();
            const auto issues = provider.take("issues").toArray();
            provider.insert("kind", "provider");
            provider.insert("provider_index", i);
            add(std::move(provider));
            for (qint64 j = 0; j < modules.size(); ++j) {
                auto module = modules[j].toObject();
                const auto natives = module.take("natives").toObject();
                const auto imports = module.take("imports").toArray();
                const auto candidates = module.take("candidate_natives").toArray();
                module.insert("kind", "module");
                module.insert("provider_index", i);
                module.insert("module_index", j);
                add(std::move(module));
                for (const auto& name : imports)
                    add({{"kind", "import"}, {"provider_index", i}, {"module_index", j}, {"name", name}});
                for (const auto& name : candidates)
                    add({{"kind", "native_candidate"}, {"provider_index", i}, {"module_index", j}, {"name", name}});
                for (auto it = natives.begin(); it != natives.end(); ++it)
                    add({{"kind", "native"}, {"provider_index", i}, {"module_index", j}, {"name", it.key()}, {"signature", it.value()}});
            }
            for (const auto& issue : issues) {
                auto row = issue.toObject();
                row.insert("kind", "issue"); row.insert("provider_index", i);
                add(std::move(row));
            }
        }
        for (const auto& item : ignored) add({{"kind", "undescribed_dll"}, {"path", item}});
        for (const auto& item : unknown) add({{"kind", "unrecognized_directory"}, {"path", item}});
        if (rows.isEmpty() && offset < seen)
            return Failure("EXTERNAL_DEPENDENCY_RESPONSE_BUDGET", "该条状态超过响应预算。");
        const auto next = std::min<qint64>(offset + rows.size(), seen);
        result.insert("rows", std::move(rows));
        result.insert("offset", offset);
        result.insert("total", seen);
        result.insert("next_offset", next < seen ? QJsonValue(next) : QJsonValue(QJsonValue::Null));
        result.insert("ok", true);
        return result;
    };
    server.RegisterTool(std::move(dependencies));
    for (auto tool : LuaFileToolDefinitions()) {
        const auto name = tool.name;
        // 独立服务没有打开的地图：保留同一份清单与参数，但在说明里标明只能通过编辑器端口执行。
        tool.description = QStringLiteral("仅编辑器 MCP 端口可用（独立服务只校验参数）。") + tool.description;
        tool.handler = [name](const QJsonObject& args) { return InvokeLuaFileTool(name, args, {}); };
        server.RegisterTool(std::move(tool));
    }
}
} // namespace War3Map::Mcp
