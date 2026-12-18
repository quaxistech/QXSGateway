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
        self.assertEqual(len(self.records), 349)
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
        self.assertEqual(len({(r["group"], r["id"]) for r in self.records}), 349)
        self.assertEqual([x["profile"] for x in self.inventory["rest"]], ["uta-v3"])
        self.assertEqual(self.inventory["source_corpus"]["records"], 349)

    def test_aliases_are_not_silently_removed(self):
        endpoints = defaultdict(set)
        for r in self.records:
            endpoints[(r["method"], r["path"])].add((r["group"], r["id"]))
        self.assertEqual(len(endpoints), 345)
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
        self.assertEqual(len(examples), 396)
        self.assertEqual(Counter(e["verdict"] for e in examples), {"valid": 360, "invalid": 36})
        self.assertEqual(sum(len(r["structural_cases"]) for r in self.records), 698)
        self.assertEqual(self.audit["counts"]["schemas"], 698)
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

    def test_additional_interfaces_match_catalog_and_audit(self):
        interface_rows = self.inventory["additional_interfaces"]
        rows = {r["name"]: r for r in interface_rows}
        self.assertEqual(len(interface_rows), len(rows))
        self.assertEqual(set(rows), {"uta-ws-json", "uta-sbe", "agent-hub-mcp", "demo-vip-lo-la"})
        runtime = read(ROOT / "protocols.json")
        counts = Counter(r["profile"] for r in runtime["streams"])
        ws = rows["uta-ws-json"]
        self.assertEqual(ws["public_live_channels"], counts["uta-ws-public"])
        self.assertEqual(ws["public_demo_channels"], counts["uta-ws-public-demo"])
        reviewed = read(DATA / "ws-r21-review.json")["records"]
        self.assertEqual(ws["public_live_with_data"], 1 + sum(r["evidence"] == "LIVE_VERIFIED" for r in reviewed))
        self.assertEqual(ws["public_demo_with_data"], counts["uta-ws-public-demo"])
        self.assertEqual(ws["private_live_acks"], ws["private_live_channels"])
        self.assertEqual(ws["private_live_with_data"], 2)
        self.assertEqual(ws["authenticated_reality_channels"], counts["uta-ws-reality"])
        self.assertEqual(ws["reality_access_denial"]["channels"], counts["uta-ws-reality"])
        self.assertEqual(ws["reality_access_denial"]["exchange_code"], 30035)
        self.assertEqual(sum(ws[key] for key in ("public_live_channels", "public_demo_channels",
                                                "authenticated_reality_channels", "private_live_channels",
                                                "private_demo_channels")), 43)
        self.assertEqual((ws["trading_rpc_live"], ws["trading_rpc_demo"]), (6, 6))
        sbe = rows["uta-sbe"]
        xml = self.protocol_audit["current_xml"]
        self.assertEqual(sbe["channels"], [t["name"] for t in xml["templates"]])
        self.assertEqual(sbe["schema_version"], xml["version"])
        self.assertEqual(sbe["live_verified_channels"], counts["uta-sbe"])
        self.assertEqual(sbe["status"], "LIVE_VERIFIED")
        mcp = rows["agent-hub-mcp"]
        self.assertEqual(mcp["discovery_version"], read(ROOT / "ai/mcp.json")["confirmed_version"])
        tools = read(ROOT / "ai/tools.json")
        self.assertEqual(mcp["reviewed_public_operations"], len(tools["operations"]))
        live = read(DATA / "mcp-gateway-live.json")
        self.assertEqual(live["catalog_revision"], tools["catalog_revision"])
        self.assertEqual(tools["catalog_revision"], read(ROOT / "manifest.json")["revision"])
        self.assertEqual(live["transport"], "gatewayd-unix-ipc")
        self.assertEqual(set(live["operations"]), {r["id"] for r in tools["operations"]})
        self.assertEqual(mcp["live_verified_public_operations"], len(live["operations"]))
        for result in live["operations"].values():
            self.assertEqual((result["http_status"], result["delivery"]), (200, "RESPONSE_RECEIVED"))
            self.assertGreater(result["raw_bytes"], 0)
            self.assertIs(result["is_error"], False)
            self.assertIs(result["schema_valid"], True)
        self.assertIs(mcp["tool_execution_coverage_complete"], False)
        self.assertEqual(self.inventory["source_corpus"]["live_mcp_tools_verified"],
                         self.protocol_audit["live_mcp_tools_verified"])
        self.assertIs(rows["demo-vip-lo-la"]["demo_private_live_verified"], False)


if __name__ == "__main__":
    unittest.main()
