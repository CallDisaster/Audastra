"""plugin_api.py 的自检：描述文件自洽、生成物是最新的、和导出表的核对能发现各种不一致。不启动编辑器。"""
from __future__ import annotations

import copy
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import plugin_api


def dumps_from(api: dict) -> dict:
    """按描述文件造出和编辑器导出同样形状的三张表。"""
    services = [{"id": r["id"], "contract": r["contract"], "provider": "core", "implementation": "x",
                 "replace": r["replace"], "hookable": r["hookable"], "bound": False} for r in api["services"]]
    slots = [{"id": r["id"], "contract": r["contract"], "kind": r["kind"], "owner": r["owner"], "open": r["open"],
              "groups": [g["name"] for g in r["groups"]], "context": [c["name"] for c in r["context"]], "items": []}
             for r in api["slots"]]
    events = [{"id": r["id"], "contract": r["contract"],
               "fields": [{"name": f["name"], "type": f["type"]} for f in r["fields"]], "subscribers": []}
              for r in api["events"]]
    return {"services": services, "slots": slots, "events": events}


class PluginApiTests(unittest.TestCase):
    def setUp(self) -> None:
        self.api = plugin_api.load()
        self.work = tempfile.TemporaryDirectory()
        self.addCleanup(self.work.cleanup)

    def verify(self, dumps: dict) -> list:
        paths = {}
        for name, rows in dumps.items():
            path = Path(self.work.name) / f"{name}.json"
            path.write_text(json.dumps({"format": 1, "count": len(rows), name: rows}), encoding="utf-8")
            paths[name] = str(path)
        return plugin_api.verify(self.api, paths["services"], paths["slots"], paths["events"])

    def test_generated_files_are_current(self) -> None:
        for path, text in plugin_api.generated(self.api).items():
            self.assertTrue(plugin_api._same(path, text), str(path))

    def test_records_are_sorted_and_complete(self) -> None:
        for kind in ("services", "slots", "events"):
            ids = [record["id"] for record in self.api[kind]]
            self.assertEqual(ids, sorted(ids), kind)
            self.assertTrue(ids, kind)

    def test_matching_dumps_pass(self) -> None:
        self.assertEqual(self.verify(dumps_from(self.api)), [])

    def test_missing_and_extra_entries_are_reported(self) -> None:
        for name in ("services", "slots", "events"):
            dumps = dumps_from(self.api)
            removed = dumps[name].pop()
            problems = self.verify(dumps)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn(removed["id"], problems[0])
            dumps = dumps_from(self.api)
            extra = copy.deepcopy(dumps[name][0])
            extra["id"] = "zz.extra"
            dumps[name].append(extra)
            problems = self.verify(dumps)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn("zz.extra", problems[0])

    def test_differences_are_reported(self) -> None:
        changes = [("services", "contract", "9.9.9"), ("services", "hookable", None), ("services", "replace", "unsafe"),
                   ("slots", "contract", "9.9.9"), ("slots", "groups", ["other"]), ("slots", "context", ["other"]),
                   ("slots", "open", None), ("slots", "owner", "someone"), ("slots", "kind", "entry"),
                   ("events", "contract", "9.9.9"), ("events", "fields", [{"name": "x", "type": "string"}])]
        for name, key, value in changes:
            dumps = dumps_from(self.api)
            row = dumps[name][0]
            row[key] = (not row[key]) if value is None else value
            problems = self.verify(dumps)
            self.assertEqual(len(problems), 1, (name, key, problems))
            self.assertIn(row["id"], problems[0])

    def test_field_order_and_type_are_part_of_the_contract(self) -> None:
        dumps = dumps_from(self.api)
        row = next(event for event in dumps["events"] if len(event["fields"]) >= 2)
        row["fields"].reverse()
        self.assertEqual(len(self.verify(dumps)), 1)
        dumps = dumps_from(self.api)
        row = next(event for event in dumps["events"] if event["fields"])
        row["fields"][0]["type"] = "integer" if row["fields"][0]["type"] != "integer" else "string"
        self.assertEqual(len(self.verify(dumps)), 1)

    def test_reserved_names_never_pass(self) -> None:
        reserved = self.api["reserved"]
        for name in ("plugins.registry", "save.backup", "save.backup.policy", "kernel.x", "kernel"):
            self.assertTrue(plugin_api.is_reserved(name, reserved), name)
        for name in ("save.participants", "shell.menus", "saves.backup", "save.backups"):
            self.assertFalse(plugin_api.is_reserved(name, reserved), name)
        dumps = dumps_from(self.api)
        row = copy.deepcopy(dumps["services"][0])
        row["id"] = "safeMode.switch"
        dumps["services"].append(row)
        self.assertTrue(any("留在内核里" in problem for problem in self.verify(dumps)))

    def test_broken_description_is_refused(self) -> None:
        def broken(change) -> None:
            root = Path(self.work.name) / "api"
            shutil.rmtree(root, ignore_errors=True)
            shutil.copytree(plugin_api.API_DIR, root)
            change(root)
            with self.assertRaises(plugin_api.ApiError):
                plugin_api.load(root)

        def edit(relative: str, change) -> None:
            def apply(root: Path) -> None:
                path = root / relative
                record = json.loads(path.read_text(encoding="utf-8"))
                change(record)
                path.write_text(json.dumps(record, ensure_ascii=False), encoding="utf-8")
            broken(apply)

        edit("events/map.opened.json", lambda record: record.pop("summary"))
        edit("events/map.opened.json", lambda record: record.update(contract="1.0"))
        edit("events/map.opened.json", lambda record: record["fields"][0].update(type="float"))
        edit("events/map.opened.json", lambda record: record["fields"].append(dict(record["fields"][0])))
        edit("slots/menus.file.json", lambda record: record.update(kind="window"))
        edit("slots/menus.file.json", lambda record: record.update(id="menus.other"))
        edit("services/shell.events.json", lambda record: record.update(replace="maybe"))
        edit("services/shell.events.json", lambda record: record.update(extra=1))
        edit("reserved.json", lambda record: record.update(ids=list(reversed(record["ids"]))))
        broken(lambda root: (root / "reserved.json").unlink())


if __name__ == "__main__":
    unittest.main()
