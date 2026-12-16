#!/usr/bin/env python3
"""插件接口描述文件（sdk/plugins/api）的工具。

描述文件是给插件作者和以后各语言绑定看的那一份：每个服务、每个插槽、每种事件一个 JSON 文件，
只写与语言无关的东西（id、契约版本、分组、字段名和类型）。编辑器里实际登记的表以代码为准，
这里的检查保证两边不走样：多一个、少一个、版本或字段不同都算不一致。

  plugin_api.py generate    由描述文件生成参考文档（sdk/plugins/api/README.md）和 C++ 常量头
  plugin_api.py check       生成结果和仓库里的是否一致（不写文件）
  plugin_api.py verify --services a.json --slots b.json --events c.json
                            描述文件和编辑器导出的三张表（--dump-services、--dump-slots、--dump-events）是否一致
  plugin_api.py verify-editor --editor war3-map-editor.exe --work <临时目录>
                            先让编辑器导出三张表，再做同样的核对（测试用）
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
API_DIR = ROOT / "sdk" / "plugins" / "api"
README = API_DIR / "README.md"
HEADER = ROOT / "include" / "War3MapCore" / "Plugins" / "PluginApi.generated.h"

FIELD_TYPES = ("string", "integer", "boolean", "string_list")
# 插件能调用的工具分六档；本版只开放前两档（tools.json 里只能出现这两档）。
TOOL_TIERS = ("map.read", "map.edit")
TOOL_NAME = re.compile(r"^[a-z][a-z0-9_]*$")
SLOT_KINDS = ("menu", "context_menu", "toolbar", "panel", "entry")
REPLACE = ("no", "restricted_lua", "unsafe", "native")
CONTRACT = re.compile(r"^(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})$")
ID = re.compile(r"^[a-z][A-Za-z0-9_]*(\.[a-z][A-Za-z0-9_]*)+$")
NAME = re.compile(r"^[a-z][A-Za-z0-9_]*$")

KEYS = {
    "services": {"id", "contract", "summary", "replace", "hookable", "methods"},
    "slots": {"id", "contract", "summary", "kind", "owner", "open", "groups", "context"},
    "events": {"id", "contract", "summary", "fields"},
}


class ApiError(Exception):
    pass


def _named_list(path: Path, record: dict, key: str, typed: bool) -> None:
    items = record[key]
    if not isinstance(items, list):
        raise ApiError(f"{path}: {key} 要是列表")
    seen = set()
    for item in items:
        allowed = {"name", "summary", "type"} if typed else {"name", "summary"}
        if not isinstance(item, dict) or set(item) - allowed or "name" not in item or "summary" not in item:
            raise ApiError(f"{path}: {key} 的每一项要有 name 和 summary" + ("、type" if typed else ""))
        if not NAME.match(item["name"]) or item["name"] in seen:
            raise ApiError(f"{path}: {key} 里的名字“{item['name']}”写法不对或重复")
        if typed and item.get("type") not in FIELD_TYPES:
            raise ApiError(f"{path}: {key}.{item['name']} 的类型要是 {', '.join(FIELD_TYPES)} 之一")
        if not item["summary"].strip():
            raise ApiError(f"{path}: {key}.{item['name']} 缺说明")
        seen.add(item["name"])


def load(api_dir: Path = API_DIR) -> dict:
    """读入并校验全部描述文件，返回 {类别: [记录…]}，各按 id 排序。"""
    result = {}
    for kind, keys in KEYS.items():
        records = []
        for path in sorted((api_dir / kind).glob("*.json")):
            try:
                record = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError) as error:
                raise ApiError(f"{path}: 读不出来（{error}）") from error
            if not isinstance(record, dict) or set(record) != keys:
                missing = sorted(keys - set(record)) if isinstance(record, dict) else sorted(keys)
                extra = sorted(set(record) - keys) if isinstance(record, dict) else []
                raise ApiError(f"{path}: 字段不对，缺 {missing}，多 {extra}")
            if not ID.match(record["id"]) or path.name != record["id"] + ".json":
                raise ApiError(f"{path}: id 写法不对，或文件名不是“id.json”")
            if not CONTRACT.match(record["contract"]):
                raise ApiError(f"{path}: 契约版本要写成三段数字")
            if not isinstance(record["summary"], str) or not record["summary"].strip():
                raise ApiError(f"{path}: 缺说明")
            if kind == "services":
                if record["replace"] not in REPLACE or not isinstance(record["hookable"], bool):
                    raise ApiError(f"{path}: replace 要是 {', '.join(REPLACE)} 之一，hookable 要是布尔值")
                if not isinstance(record["methods"], list):
                    raise ApiError(f"{path}: methods 要是列表")
            elif kind == "slots":
                if record["kind"] not in SLOT_KINDS or not isinstance(record["open"], bool) or not record["owner"]:
                    raise ApiError(f"{path}: kind 要是 {', '.join(SLOT_KINDS)} 之一，open 要是布尔值，owner 不能空")
                _named_list(path, record, "groups", typed=False)
                _named_list(path, record, "context", typed=True)
            else:
                _named_list(path, record, "fields", typed=True)
            records.append(record)
        result[kind] = sorted(records, key=lambda record: record["id"])  # 按 id 排，不按文件名
    reserved_path = api_dir / "reserved.json"
    try:
        reserved = json.loads(reserved_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ApiError(f"{reserved_path}: 读不出来（{error}）") from error
    if set(reserved) != {"summary", "namespaces", "ids"}:
        raise ApiError(f"{reserved_path}: 要有 summary、namespaces、ids 三项")
    for key in ("namespaces", "ids"):
        names = reserved[key]
        if not isinstance(names, list) or names != sorted(set(names)) or not all(isinstance(name, str) and name for name in names):
            raise ApiError(f"{reserved_path}: {key} 要是排好序、不重复的名字列表")
    result["reserved"] = reserved
    tools_path = api_dir / "tools.json"
    try:
        tools = json.loads(tools_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ApiError(f"{tools_path}: 读不出来（{error}）") from error
    if not isinstance(tools, dict) or set(tools) != {"summary", "tools"} or not isinstance(tools["tools"], list):
        raise ApiError(f"{tools_path}: 要有 summary、tools 两项，tools 是列表")
    names = []
    for tool in tools["tools"]:
        if not isinstance(tool, dict) or set(tool) != {"name", "tier", "summary"}:
            raise ApiError(f"{tools_path}: 每个工具要有 name、tier、summary 三项")
        if not TOOL_NAME.match(tool["name"]) or tool["tier"] not in TOOL_TIERS or not tool["summary"].strip():
            raise ApiError(f"{tools_path}: 工具“{tool.get('name')}”的名字、档位（{', '.join(TOOL_TIERS)}）或说明不对")
        names.append(tool["name"])
    if names != sorted(set(names)):
        raise ApiError(f"{tools_path}: 工具要按名字排好序、不重复")
    result["tools"] = tools
    # 工具参考（说明和参数 schema）由 qt-live-editor-tools 测试从编辑器实际登记的工具表导出；有这份文件时要和名单一一对应。
    reference_path = api_dir / "tools.reference.json"
    result["tool_reference"] = None
    if reference_path.exists():
        try:
            reference = json.loads(reference_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise ApiError(f"{reference_path}: 读不出来（{error}）") from error
        listed = [tool.get("name") for tool in reference.get("tools", [])] if isinstance(reference, dict) else None
        if listed != names:
            raise ApiError(f"{reference_path}: 工具和 tools.json 对不上，重新从测试导出")
        result["tool_reference"] = reference["tools"]
    return result


def is_reserved(service_id: str, reserved: dict) -> bool:
    # 和 IsKernelReservedServiceId 一样：名字空间整个留着，单个名字连同它下面的子项留着。
    names = list(reserved["namespaces"]) + list(reserved["ids"])
    return any(service_id == name or service_id.startswith(name + ".") for name in names)


# ── 生成 ──

def _cell(text: str) -> str:
    return text.replace("|", "\\|").replace("\n", " ")


def _schema_type(schema: dict) -> str:
    kind = schema.get("type", "")
    if isinstance(kind, list):
        kind = " / ".join(str(item) for item in kind)
    if kind == "array" and isinstance(schema.get("items"), dict) and schema["items"].get("type"):
        kind = f"array（{schema['items']['type']}）"
    if "enum" in schema:
        kind += "：" + "、".join(f"`{json.dumps(value, ensure_ascii=False)}`" for value in schema["enum"])
    return kind or "任意"


def _property_rows(properties: dict, required: set, prefix: str, depth: int) -> list:
    # 嵌套对象的字段展开成“外层.内层”，最多两层。
    rows = []
    for name, field in properties.items():
        field = field if isinstance(field, dict) else {}
        rows.append(f"| `{prefix}{name}` | {_cell(_schema_type(field))} | {_yes(name in required)} | {_cell(field.get('description', ''))} |")
        nested = field.get("properties")
        if depth < 1 and field.get("type") == "object" and isinstance(nested, dict) and nested:
            rows += _property_rows(nested, set(field.get("required") or []), f"{prefix}{name}.", depth + 1)
    return rows


def _shape_rows(shape, path: str, rows: list) -> None:
    # 结果结构展开成“路径 类型”；数组写成 路径[]，取第一项的结构。
    if isinstance(shape, dict):
        if path:
            rows.append((path, "object"))
        for key, value in shape.items():
            _shape_rows(value, f"{path}.{key}" if path else key, rows)
    elif isinstance(shape, list):
        rows.append((path, "array"))
        if shape:
            _shape_rows(shape[0], f"{path}[]", rows)
    else:
        rows.append((path, str(shape)))


def _tool_reference_lines(reference: list) -> list:
    lines = ["", "### 各工具的参数", "",
             "从编辑器实际登记的工具表导出（[tools.reference.json](tools.reference.json)）。“必填”以外的参数可以不写。"]
    for tool in reference:
        schema = tool.get("inputSchema") or {}
        properties = schema.get("properties") or {}
        required = set(schema.get("required") or [])
        lines += ["", f"#### `{tool['name']}`（{tool['tier']}）", "", _cell(tool.get("description", ""))]
        if not properties:
            lines += ["", "没有参数。"]
        else:
            lines += ["", "| 参数 | 类型 | 必填 | 说明 |", "|---|---|---|---|"]
            lines += _property_rows(properties, required, "", 0)
        for label, shape in (tool.get("resultShapes") or {}).items():
            rows = []
            _shape_rows(shape, "", rows)
            title = "结果字段" if label == "default" else f"结果字段（{label}）"
            lines += ["", f"{title}（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：", "",
                      "| 字段 | 类型 |", "|---|---|"]
            lines += [f"| `{_cell(name)}` | {kind} |" for name, kind in rows[:80]]
            if len(rows) > 80:
                lines.append(f"| … | 另有 {len(rows) - 80} 个字段，见 tools.reference.json |")
    return lines


def _yes(flag: bool) -> str:
    return "是" if flag else "否"


REPLACE_TEXT = {
    "no": "不能",
    "restricted_lua": "受限 Lua 可以",
    "unsafe": "只有危险层可以",
    "native": "只能由原生函数表提供",
}
KIND_TEXT = {"menu": "顶栏菜单", "context_menu": "右键菜单", "toolbar": "按钮条", "panel": "停靠面板", "entry": "单个入口"}


def render_readme(api: dict) -> str:
    lines = [
        "# Audastra 插件接口一览",
        "",
        "这份文档由 `tools/dev/plugin_api.py generate` 从本目录的描述文件生成，不要手改。",
        "",
        "- `services/`：服务表里的每一项（编辑器的骨架部件）。",
        "- `slots/`：每个插槽（界面上可以往里加东西的位置）。",
        "- `events/`：每种事件。",
        "- `reserved.json`：留在内核里、永远不进服务表的名字。",
        "",
        "契约版本是三段数字。id、分组名、字段名定下来以后不改；要改含义就升契约版本。",
        "下面的服务表是编辑器内部的接口设计：“能不能整块替换”“能不能 hook”说的是接口本身允不允许，不是第三方插件这一版能不能用。",
        "这一版第三方插件能挂的只有 `mapTest.prepare` 的调用前（见开发指南 §14 和 hook-points），整块替换这一版都没有接上（清单里写了也不生效，见开发指南 §14 的 `provides`）；",
        "插槽、事件和工具向第三方开放到哪一步，看各表里的“开放”一列。",
        "服务的方法清单（`methods`）这一版都留空：现在只有编辑器内部在调用，没有哪种脚本或进程外的调用能拿来核对；",
        "等第一种对外的绑定用到某个服务时，再把那个服务的方法写进来并升契约版本。",
        "",
        "## 服务",
        "",
        "| id | 契约 | 接口能不能整块替换 | 接口能不能 hook | 说明 |",
        "|---|---|---|---|---|",
    ]
    for record in api["services"]:
        lines.append(f"| `{record['id']}` | {record['contract']} | {REPLACE_TEXT[record['replace']]} | "
                     f"{_yes(record['hookable'])} | {_cell(record['summary'])} |")
    lines += ["", "### 留在内核里的名字", "", _cell(api["reserved"]["summary"]), ""]
    lines.append("- 整个名字空间：" + "、".join(f"`{name}.*`" for name in api["reserved"]["namespaces"]))
    lines.append("- 单个名字：" + "、".join(f"`{name}`" for name in api["reserved"]["ids"]))
    lines += [
        "",
        "## 插槽",
        "",
        "贡献项的公共字段：`group`（落在哪个分组，插槽有分组时必写）、`order`（组内顺序，-99999 到 99999）、",
        "`title`、`command`（绑定的命令 id）、`when`（显示条件）。排序是 分组 → order → 插件 id → 贡献 id，和登记先后无关。",
        "菜单类插槽的组间分隔线由编辑器加，贡献的一方不加。",
        "",
        "| id | 契约 | 类型 | 开放 | 说明 |",
        "|---|---|---|---|---|",
    ]
    for record in api["slots"]:
        lines.append(f"| `{record['id']}` | {record['contract']} | {KIND_TEXT[record['kind']]} | {_yes(record['open'])} | "
                     f"{_cell(record['summary'])} |")
    for record in api["slots"]:
        if not record["groups"] and not record["context"]:
            continue
        lines += ["", f"### `{record['id']}`", ""]
        if record["groups"]:
            lines += ["分组（按显示顺序）：", ""]
            lines += [f"- `{group['name']}`：{group['summary']}" for group in record["groups"]]
        if record["context"]:
            if record["groups"]:
                lines.append("")
            lines += ["上下文：", "", "| 字段 | 类型 | 说明 |", "|---|---|---|"]
            lines += [f"| `{field['name']}` | {field['type']} | {_cell(field['summary'])} |" for field in record["context"]]
    lines += ["", "## 插件能调用的工具", "", _cell(api["tools"]["summary"]), "", "| 工具 | 档位 | 说明 |", "|---|---|---|"]
    lines += [f"| `{tool['name']}` | {tool['tier']} | {_cell(tool['summary'])} |" for tool in api["tools"]["tools"]]
    if api["tool_reference"]:
        lines += _tool_reference_lines(api["tool_reference"])
    lines += ["", "## 事件", "", "| id | 契约 | 说明 |", "|---|---|---|"]
    for record in api["events"]:
        lines.append(f"| `{record['id']}` | {record['contract']} | {_cell(record['summary'])} |")
    for record in api["events"]:
        if not record["fields"]:
            continue
        lines += ["", f"### `{record['id']}`", "", "| 字段 | 类型 | 说明 |", "|---|---|---|"]
        lines += [f"| `{field['name']}` | {field['type']} | {_cell(field['summary'])} |" for field in record["fields"]]
    return "\n".join(lines) + "\n"


def _cpp(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def render_header(api: dict) -> str:
    lines = [
        "#pragma once",
        "// 由 tools/dev/plugin_api.py generate 从 sdk/plugins/api 的描述文件生成，不要手改。",
        "// 描述文件里登记的服务、插槽、事件的 id 和契约版本，以及留在内核里的名字；测试拿它核对代码里实际登记的表。",
        "",
        "#include <string_view>",
        "",
        "namespace War3Map::Plugins::Api {",
        "",
        "struct Contract {",
        "    std::string_view id;",
        "    std::string_view contract;",
        "};",
        "",
    ]
    for kind, name in (("services", "kServices"), ("slots", "kSlots"), ("events", "kEvents")):
        lines.append(f"inline constexpr Contract {name}[] = {{")
        lines += [f"    {{{_cpp(record['id'])}, {_cpp(record['contract'])}}}," for record in api[kind]]
        lines += ["};", ""]
    for key, name in (("namespaces", "kReservedNamespaces"), ("ids", "kReservedIds")):
        lines.append(f"inline constexpr std::string_view {name}[] = {{")
        lines += [f"    {_cpp(value)}," for value in api["reserved"][key]]
        lines += ["};", ""]
    lines += [
        "// 第三方 Lua 插件能调用的工具和档位（tools.json）。不在这里的工具一律不对插件开放。",
        "struct PluginTool {",
        "    std::string_view name;",
        "    std::string_view tier; // map.read 或 map.edit",
        "};",
        "",
        "inline constexpr PluginTool kPluginTools[] = {",
    ]
    lines += [f"    {{{_cpp(tool['name'])}, {_cpp(tool['tier'])}}}," for tool in api["tools"]["tools"]]
    lines += ["};", ""]
    lines += ["} // namespace War3Map::Plugins::Api", ""]
    return "\n".join(lines)


def generated(api: dict) -> dict:
    return {README: render_readme(api), HEADER: render_header(api)}


def _same(path: Path, text: str) -> bool:
    try:
        current = path.read_bytes().decode("utf-8")
    except OSError:
        return False
    return current.replace("\r\n", "\n") == text


# ── 和编辑器导出的表核对 ──

def _load_dump(path: str, key: str) -> list:
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if data.get("format") != 1 or not isinstance(data.get(key), list):
        raise ApiError(f"{path}: 不是 format 1 的导出，或没有 {key}")
    return data[key]


def _compare(kind: str, described: dict, actual: dict, problems: list) -> None:
    for item_id in sorted(set(actual) - set(described)):
        problems.append(f"{kind} {item_id}: 编辑器里登记了，没有描述文件")
    for item_id in sorted(set(described) - set(actual)):
        problems.append(f"{kind} {item_id}: 有描述文件，编辑器里没登记")
    for item_id in sorted(set(described) & set(actual)):
        if described[item_id] != actual[item_id]:
            problems.append(f"{kind} {item_id}: 两边不一致\n    描述文件 {described[item_id]}\n    编辑器   {actual[item_id]}")


def verify(api: dict, services_path: str, slots_path: str, events_path: str) -> list:
    problems: list = []
    services = _load_dump(services_path, "services")
    _compare("服务",
             {r["id"]: (r["contract"], r["replace"], r["hookable"]) for r in api["services"]},
             {r["id"]: (r["contract"], r["replace"], r["hookable"]) for r in services}, problems)
    for record in services:
        if is_reserved(record["id"], api["reserved"]):
            problems.append(f"服务 {record['id']}: 这个名字留在内核里，不该出现在服务表")
    for record in api["services"]:
        if is_reserved(record["id"], api["reserved"]):
            problems.append(f"服务 {record['id']}: 描述文件用了留在内核里的名字")
    _compare("插槽",
             {r["id"]: (r["contract"], r["kind"], r["owner"], r["open"], [g["name"] for g in r["groups"]],
                        [c["name"] for c in r["context"]]) for r in api["slots"]},
             {r["id"]: (r["contract"], r["kind"], r["owner"], r["open"], list(r["groups"]), list(r["context"]))
              for r in _load_dump(slots_path, "slots")}, problems)
    _compare("事件",
             {r["id"]: (r["contract"], [(f["name"], f["type"]) for f in r["fields"]]) for r in api["events"]},
             {r["id"]: (r["contract"], [(f["name"], f["type"]) for f in r["fields"]])
              for r in _load_dump(events_path, "events")}, problems)
    return problems


def dump_from_editor(editor: str, work: Path) -> dict:
    """让编辑器把三张表导出到 work 目录，返回 {类别: 文件路径}。导出只读，不开窗口、不打开地图。"""
    work.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ)
    environment.setdefault("QT_QPA_PLATFORM", "offscreen")
    paths = {}
    for name in ("services", "slots", "events"):
        target = work / f"plugin-api-{name}.json"
        target.unlink(missing_ok=True)
        try:
            run = subprocess.run([editor, f"--dump-{name}", str(target)], env=environment, capture_output=True, timeout=180)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise ApiError(f"编辑器导出 {name} 没跑起来或超时（{error}）") from error
        if run.returncode != 0 or not target.is_file():
            output = (run.stdout + run.stderr).decode("utf-8", "replace").strip()
            raise ApiError(f"编辑器导出 {name} 失败（退出码 {run.returncode}）：{output[-400:]}")
        paths[name] = str(target)
    return paths


def main(argv: list) -> int:
    parser = argparse.ArgumentParser(description="插件接口描述文件：生成文档和常量头，核对和编辑器是否一致。")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("generate")
    commands.add_parser("check")
    verify_parser = commands.add_parser("verify")
    for name in ("services", "slots", "events"):
        verify_parser.add_argument("--" + name, required=True)
    editor_parser = commands.add_parser("verify-editor")
    editor_parser.add_argument("--editor", required=True)
    editor_parser.add_argument("--work", required=True)
    arguments = parser.parse_args(argv)
    try:
        api = load()
        if arguments.command == "verify-editor":
            paths = dump_from_editor(arguments.editor, Path(arguments.work))
            arguments.services, arguments.slots, arguments.events = paths["services"], paths["slots"], paths["events"]
        if arguments.command == "generate":
            for path, text in generated(api).items():
                if not _same(path, text):
                    path.write_text(text, encoding="utf-8", newline="\n")
                    print(f"wrote {path.relative_to(ROOT).as_posix()}")
            print(f"services={len(api['services'])} slots={len(api['slots'])} events={len(api['events'])} tools={len(api['tools']['tools'])}")
            return 0
        if arguments.command == "check":
            stale = [path.relative_to(ROOT).as_posix() for path, text in generated(api).items() if not _same(path, text)]
            if stale:
                print("生成的文件和描述文件不一致，请运行 tools/dev/plugin_api.py generate：" + "、".join(stale))
                return 1
            print(f"services={len(api['services'])} slots={len(api['slots'])} events={len(api['events'])} up to date")
            return 0
        problems = verify(api, arguments.services, arguments.slots, arguments.events)
        for problem in problems:
            print(problem)
        if problems:
            return 1
        print(f"services={len(api['services'])} slots={len(api['slots'])} events={len(api['events'])} match the editor")
        return 0
    except ApiError as error:
        print(str(error))
        return 2


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main(sys.argv[1:]))
