#!/usr/bin/env python3
"""Проверка состава UTA snapshot; без сети и дополнительных Python-зависимостей."""
from collections import Counter, defaultdict
from decimal import Decimal
from pathlib import Path
import json
import struct
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2] / "exchanges/bitget"
DATA = ROOT / "research/contracts"


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def reject_constant(value):
    raise ValueError(f"non-finite JSON: {value}")


def read(path):
    # Decimal вместо float: аудит не должен сам менять финансовые числа.
    return json.loads(path.read_text(encoding="utf-8"), parse_float=Decimal,
                      object_pairs_hook=unique, parse_constant=reject_constant)


class SourceInventoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.manifest = read(DATA / "manifest.json")
        cls.groups = read(DATA / "groups.json")
        cls.records = [r for g in cls.manifest["groups"] for r in read(DATA / g["file"])]
        cls.audit = read(DATA / "structural-audit.json")
        cls.inventory = read(ROOT / "inventory.json")
        cls.protocols = read(DATA / "protocols.json")
        cls.protocol_audit = read(DATA / "protocol-audit.json")

    def test_exact_source_scope(self):
        manifest = self.manifest
        self.assertEqual(manifest["kind"], "BITGET_SOURCE_CONTRACTS")
        self.assertIs(manifest["activated"], False)
        self.assertEqual(len(manifest["groups"]), 19)
        self.assertEqual(len(self.groups), 19)
        self.assertEqual(len(self.records), 342)
        paths = {g["file"] for g in manifest["groups"]}
        self.assertEqual(paths, {str(p.relative_to(DATA)) for p in (DATA / "groups").glob("*.json")})
        counts = {g["group"]: g["contracts"] for g in manifest["groups"]}
        self.assertEqual(counts, dict(Counter(r["group"] for r in self.records)))
        self.assertEqual(counts, {g["group"]: g["structured_count"] for g in self.groups})
        self.assertTrue(all(g["state"] == "NAVIGATION_MATCHED" and g["profile"] == "uta-v3"
                            for g in self.groups))
        self.assertTrue(all(r["profile"] == "uta-v3" and r["path"].startswith("/api/v3/") and
                            r["state"] == "SOURCE_EXTRACTED_NOT_REVIEWED" and r["executable"] is False
                            for r in self.records))
        self.assertEqual(len({(r["group"], r["id"]) for r in self.records}), 342)
        self.assertEqual([x["profile"] for x in self.inventory["rest"]], ["uta-v3"])
        self.assertEqual(self.inventory["source_corpus"]["records"], 342)

    def test_aliases_are_not_silently_removed(self):
        endpoints = defaultdict(set)
        for r in self.records:
            endpoints[(r["method"], r["path"])].add((r["group"], r["id"]))
        self.assertEqual(len(endpoints), 338)
        duplicate = {key: values for key, values in endpoints.items() if len(values) > 1}
        self.assertEqual(len(duplicate), 4)
        aliases = read(DATA / "aliases.json")
        self.assertTrue(all(a["profile"] == "uta-v3" for a in aliases))
        self.assertEqual(duplicate, {(a["method"], a["path"]): {(r["group"], r["id"])
                                     for r in a["records"]} for a in aliases})
        self.assertIn(("POST", "/api/v3/trade/place-reality-order"), duplicate)
        self.assertIn(("POST", "/api/v3/trade/cancel-reality-order"), duplicate)

    def test_structural_audit_exact_coverage(self):
        # Независимый reference audit должен покрывать каждый пример ровно
        # один раз, включая отрицательные результаты документации.
        expected = {(r["group"], r["id"], c["name"], i)
                    for r in self.records for c in r["structural_cases"]
                    for i, _ in enumerate(c["examples"])}
        examples = self.audit["examples"]
        actual = {(e["group"], e["id"], e["case"], e["example_index"]) for e in examples}
        self.assertEqual(expected, actual)
        self.assertEqual(len(actual), len(examples))
        self.assertEqual(len(examples), 386)
        self.assertEqual(Counter(e["verdict"] for e in examples), {"valid": 350, "invalid": 36})
        self.assertEqual(sum(len(r["structural_cases"]) for r in self.records), 684)
        self.assertEqual(self.audit["counts"]["schemas"], 684)
        self.assertEqual(len(self.audit["source_example_conflicts"]), 36)
        self.assertEqual(self.audit["schema_errors"], [])
        self.assertIs(self.audit["semantic_approval"], False)
        self.assertEqual(self.audit["executable_operations"], 0)

    def test_v3_evidence_and_copy_trading(self):
        evidence = read(DATA / "legacy-evidence.json")
        self.assertTrue(evidence)
        self.assertTrue(all(e["profile"] == "uta-v3" and e["path"].startswith("/api/v3/") and
                            e["sources"] for e in evidence))
        self.assertTrue(all(s["source"].startswith("https://www.bitget.com/legacy-docs/uta/")
                            for e in evidence for s in e["sources"]))
        # Не отбрасываем настоящее V3 evidence только из-за старого адреса
        # документации; неоднозначный POST по-прежнему не runtime descriptor.
        self.assertTrue(any(e["method"] == "POST" and e["path"] == "/api/v3/account/sub-deposit-records"
                            and not e["current_structured_match"] for e in evidence))
        copies = [r for r in self.records if r["group"] == "copy-trading"]
        self.assertEqual(len(copies), 27)
        self.assertIn(("POST", "/api/v3/copy/futures/follower-settings"), {(r["method"], r["path"]) for r in copies})
        self.assertIn(("GET", "/api/v3/copy/futures/current-copy"), {(r["method"], r["path"]) for r in copies})
        order = next(r for r in self.records if r["id"] == "utaTradeOrderPlaceOrder")
        fields = order["source_operation"]["requestBody"]["content"][0]["schema"]["properties"]
        self.assertIn("[0.001, 0.05]", fields["slippageTolerance"]["description"])
        self.assertIn("quote coin", fields["qty"]["description"])
        rules = read(DATA / "reviewed-rules.json")
        self.assertEqual(len(rules["records"]), 4)
        self.assertTrue(all(r["path"].startswith("/api/v3/") and not r["executable"] for r in rules["records"]))
        self.assertIs(rules["business_validation_complete"], False)

    def test_current_protocols(self):
        self.assertEqual(len(self.protocols), 35)
        self.assertEqual(len({p["source"] for p in self.protocols}), 35)
        self.assertTrue(all(p["source"].startswith(("https://www.bitget.com/docs/uta/",
                            "https://www.bitget.com/legacy-docs/uta/error-code/")) for p in self.protocols))
        mcp = next(p for p in self.protocols if p["source"].endswith("/agent-hub"))
        self.assertEqual(mcp["headings"][0], "1. Current version (use this one)")
        self.assertFalse(any("Legacy system (being phased out)" in h for h in mcp["headings"]))
        self.assertIs(self.protocol_audit["live_mcp_tools_verified"], False)
        saved = {p["source"]: p for p in self.protocols}
        examples = self.protocol_audit["ws_examples"]
        self.assertEqual(len(examples), self.protocol_audit["ws_example_count"])
        self.assertEqual(len(examples), 87)
        for e in examples:
            self.assertTrue(e["source"].startswith("https://www.bitget.com/docs/uta/websocket/"))
            value = saved[e["source"]]["examples"][e["example_index"]]
            self.assertEqual(value["parsed_format"], "json")

    def test_current_sbe_xml_and_sample(self):
        path = ROOT / "schemas/sbe/bitget-v5.xml"
        self.assertEqual(list(path.parent.glob("*.xml")), [path])
        schema = ET.parse(path).getroot()
        self.assertEqual(schema.attrib["id"], "1")
        self.assertEqual(schema.attrib["version"], "5")
        self.assertEqual(schema.attrib["byteOrder"], "littleEndian")
        templates = {int(m.attrib["id"]): m for m in schema if m.tag.rsplit("}", 1)[-1] == "message"}
        self.assertEqual(set(templates), {1001, 1002, 1003})
        current = self.protocol_audit["current_xml"]
        self.assertEqual(current["version"], 5)
        self.assertEqual([t["root_bytes"] for t in current["templates"]], [40, 64, 16])
        samples = self.protocol_audit["binary_samples"]
        self.assertEqual(len(samples), 1)
        sample = samples[0]
        raw = bytes.fromhex(sample["frame_hex"])
        self.assertEqual(len(raw), sample["frame_bytes"])
        self.assertEqual(struct.unpack_from("<HHHH", raw), (40, 1001, 1, 5))
        self.assertIs(sample["matches_current_version"], True)
        self.assertEqual(sample["issues"], [])
        self.assertIs(sample["production_fixture_approved"], False)
        excluded = self.protocol_audit["excluded_source_examples"]
        self.assertEqual({e["template_id"] for e in excluded}, {1002, 1003})
        self.assertTrue(all("frame_hex" not in e for e in excluded))


if __name__ == "__main__":
    unittest.main()
