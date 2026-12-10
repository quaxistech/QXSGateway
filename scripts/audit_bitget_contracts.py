#!/usr/bin/env python3
"""Независимая offline-проверка структурных схем документации.

Используется Python jsonschema только как независимый reference validator
при разработке. Это НЕ runtime dependency QXSGateway. Суммы, цены и
проценты читаются как Decimal, не float. Ошибки в официальных примерах
сохраняются в отчёте; схема и пример не исправляются автоматически.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from decimal import Decimal
import json
from pathlib import Path
import sys

def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def reject_constant(value):
    raise ValueError(f"non-finite JSON number: {value}")

ROOT = Path(__file__).resolve().parents[1]
DEFAULT = ROOT / "exchanges/bitget/research/contracts"


def load(path):
    with path.open(encoding="utf-8") as source:
        return json.load(source, parse_float=Decimal, parse_constant=reject_constant,
                         object_pairs_hook=unique)


def validators():
    from jsonschema import Draft202012Validator, validators as factory
    # JSON Schema integer — математически целое число, даже если исходная
    # лексема была 1.0 или 1e0. bool не относится к числам.
    types = Draft202012Validator.TYPE_CHECKER.redefine(
        "integer", lambda _c, v: (isinstance(v, int) and not isinstance(v, bool)) or
        (isinstance(v, Decimal) and v.is_finite() and v == v.to_integral_value()))
    types = types.redefine("number", lambda _c, v: isinstance(v, (int, Decimal)) and not isinstance(v, bool))
    return Draft202012Validator, factory.extend(Draft202012Validator, type_checker=types)


def pointer(parts):
    return "".join("/" + str(x).replace("~", "~0").replace("/", "~1") for x in parts)


def issues(validator, value):
    # Не копируем содержимое ошибочного поля в диагностику. Достаточно
    # JSON Pointer и keyword; оригинальное значение уже есть в fixture.
    result = [{"instance": pointer(e.absolute_path), "schema": pointer(e.absolute_schema_path),
               "keyword": str(e.validator)} for e in validator.iter_errors(value)]
    return sorted(result, key=lambda x: (x["instance"], x["schema"], x["keyword"]))


def audit(root):
    Draft, Validator = validators()
    manifest = load(root / "manifest.json")
    if manifest.get("kind") != "BITGET_SOURCE_CONTRACTS" or manifest.get("activated") is not False:
        raise ValueError("not an offline source corpus")
    results, conflicts, schema_errors = [], [], []
    counts = Counter()
    modern = defaultdict(list)
    ids = set()
    for group in manifest["groups"]:
        name = group["group"]
        if group["file"] != f"groups/{name}.json" or not name.replace("-", "").isalnum():
            raise ValueError("invalid group path")
        records = load(root / group["file"])
        if len(records) != group["contracts"]:
            raise ValueError("group count mismatch")
        for record in records:
            oid = record["id"]
            if (record["group"] != name or (name, oid) in ids or
                    record["executable"] is not False or record["profile"] != "uta-v3" or
                    not record["path"].startswith("/api/v3/")):
                raise ValueError("invalid source record")
            ids.add((name, oid))
            counts["contracts"] += 1
            for case in record["structural_cases"]:
                cid = case["name"]
                schema = case["schema"]
                try:
                    Draft.check_schema(schema)
                except Exception as e:
                    schema_errors.append({"group": name, "id": oid, "case": cid, "reason": str(e)[:512]})
                    continue
                counts["schemas"] += 1
                v = Validator(schema)
                if case["location"] == "response":
                    modern[(record["profile"], record["method"], record["path"])].append((name, oid, cid, v))
                for i, ex in enumerate(case["examples"]):
                    errors = issues(v, ex["value"])
                    verdict = "invalid" if errors else "valid"
                    counts[f'{case["location"]}_{verdict}'] += 1
                    item = {"group": name, "id": oid, "case": cid, "example_index": i,
                            "example_name": ex["name"], "verdict": verdict}
                    results.append(item)
                    if errors:
                        conflicts.append({**item, "path": record["path"], "source_urls": record["source_urls"],
                                          "issues": errors})
    # Сравнение примеров предыдущей документации с актуальной схемой —
    # только дополнительное evidence. Legacy не повышается до current.
    legacy_counts = Counter()
    legacy_conflicts = []
    for record in load(root / "legacy-evidence.json"):
        key = (record["profile"], record["method"], record["path"])
        candidates = modern.get(key, [])
        if not candidates:
            continue
        for source in record["sources"]:
            for i, ex in enumerate(source.get("examples", [])):
                if ex["format"] not in ("json", "json_like_unparsed"):
                    continue
                try:
                    value = json.loads(ex["raw"], parse_float=Decimal, parse_constant=reject_constant, object_pairs_hook=unique)
                except (ValueError, RecursionError):
                    legacy_counts["unparseable"] += 1
                    continue
                # Только однозначно узнаваемый success envelope. Ошибки
                # отдельно сохраняются в legacy-evidence, а не проверяются
                # по success-схеме и не считаются несовместимостью.
                if not isinstance(value, dict) or value.get("code") != "00000" or "data" not in value:
                    legacy_counts["not_success_envelope"] += 1
                    continue
                for name, oid, cid, validator in candidates:
                    errs = issues(validator, value)
                    legacy_counts["invalid" if errs else "valid"] += 1
                    if errs:
                        legacy_conflicts.append({"group": name, "id": oid, "case": cid, "path": key[2],
                                                 "source": source["source"], "example_index": i, "issues": errs})
    report = {"schema_version": 1, "kind": "BITGET_STRUCTURAL_AUDIT", "standard": "JSON Schema Draft 2020-12",
              "counts": dict(counts), "schema_errors": schema_errors,
              "examples": results, "source_example_conflicts": conflicts,
              "legacy_cross_check": dict(legacy_counts), "legacy_conflicts": legacy_conflicts,
              "semantic_approval": False, "executable_operations": 0}
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root", nargs="?", type=Path, default=DEFAULT)
    p.add_argument("--write", action="store_true", help="Explicitly regenerate the reference report")
    args = p.parse_args()
    report = audit(args.root)
    target = args.root / "structural-audit.json"
    if args.write:
        # Отчёт содержит только целые счётчики и диагностические строки.
        target.write_text(json.dumps(report, ensure_ascii=False, sort_keys=True,
                                     separators=(",", ":")) + "\n", encoding="utf-8")
    elif load(target) != report:
        raise ValueError("reference audit differs; review before regenerating")
    print(json.dumps({"counts": report["counts"], "schema_errors": len(report["schema_errors"]),
                      "source_example_conflicts": len(report["source_example_conflicts"]),
                      "legacy_cross_check": report["legacy_cross_check"]}, ensure_ascii=False))
    return 1 if report["schema_errors"] else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError, ImportError) as error:
        print(f"AUDIT FAILED: {error}", file=sys.stderr)
        sys.exit(1)
