#!/usr/bin/env python3
"""Офлайн-аудит опубликованных WS/SBE примеров. Не production codec."""
from __future__ import annotations

from decimal import Decimal
from pathlib import Path
import argparse
import re
import struct
import xml.etree.ElementTree as ET

from import_bitget_contracts import loads, write_json, Number

ROOT = Path(__file__).resolve().parents[1] / "exchanges/bitget/research/contracts"


def as_int(v):
    return int(v.raw) if isinstance(v, Number) else int(v)


def frame(raw):
    data = bytearray()
    for line in raw.splitlines():
        part = line.split("<-", 1)[0].strip()
        if part:
            if not re.fullmatch(r"[0-9A-Fa-f]{2}(?:\s+[0-9A-Fa-f]{2})*", part):
                raise ValueError("unexpected hex notation")
            data.extend(bytes.fromhex(part))
    if len(data) < 8:
        raise ValueError("truncated SBE header")
    return bytes(data)


def compare(decoded, expected, path=""):
    """Сравниваем только реально декодированные поля, включая точные цены."""
    issues = []
    if isinstance(decoded, dict):
        for k, v in decoded.items():
            if k not in expected:
                issues.append({"field": path + "/" + k, "kind": "missing_in_example"})
            else:
                issues.extend(compare(v, expected[k], path + "/" + k))
    elif isinstance(decoded, list):
        if len(decoded) != len(expected):
            issues.append({"field": path, "kind": "count_mismatch"})
        for i, (a, b) in enumerate(zip(decoded, expected)):
            issues.extend(compare(a, b, path + "/" + str(i)))
    else:
        e = expected.raw if isinstance(expected, Number) else expected
        if isinstance(decoded, Decimal):
            equal = decoded == Decimal(e)
        elif isinstance(decoded, int):
            equal = decoded == int(e)
        else:
            equal = decoded == e
        if not equal:
            issues.append({"field": path, "kind": "value_mismatch", "wire": str(decoded), "documented": str(e)})
    return issues


def decode_documented_sample(data):
    # Только три точных версии опубликованных примеров. Не пытаемся
    # декодировать другие версии и не используем результат в runtime.
    block, template, schema, version = struct.unpack_from("<HHHH", data)
    if schema != 1 or (template, version, block) not in {(1001, 5, 40), (1002, 2, 56), (1003, 4, 8)}:
        raise ValueError("unsupported sample layout")
    if len(data) < 8 + block:
        raise ValueError("truncated root")
    result = {"header": {"block_length": block, "template_id": template, "schema_id": schema, "version": version}}
    pos = 8 + block
    def group(expected):
        nonlocal pos
        width, count = struct.unpack_from("<HH", data, pos)
        pos += 4
        if width != expected or count > 1000 or pos + width * count > len(data):
            raise ValueError("invalid group bounds")
        out = [data[i:i+width] for i in range(pos, pos+width*count, width)]
        pos += width * count
        return out
    def fixed(value, exponent):
        # Decimal из целого mantissa, ни одного float.
        return Decimal(value).scaleb(exponent)
    if template == 1001:
        ts, seq, pe, se, sts, category, pseq, action = struct.unpack_from("<QQbbQBQB", data, 8)
        result.update(ts=ts, seq=seq, price_exponent=pe, size_exponent=se, sts=sts,
                      category=category, pseq=pseq, depth_action=action)
        for name in ("asks", "bids"):
            result[name] = [{"price": fixed(p, pe), "size": fixed(q, se)}
                            for p, q in (struct.unpack("<qq", x) for x in group(16))]
    elif template == 1002:
        ts, bp, bs, ap, aq, pe, se, seq = struct.unpack_from("<QqqqqbbQ", data, 8)
        result.update(ts=ts, seq=seq, price_exponent=pe, size_exponent=se,
                      bid1_price=fixed(bp, pe), bid1_size=fixed(bs, se),
                      ask1_price=fixed(ap, pe), ask1_size=fixed(aq, se))
    else:
        pe, se = struct.unpack_from("<bb", data, 8)
        result.update(price_exponent=pe, size_exponent=se, trades=[])
        for row in group(40):
            ts, eid, price, qty, side, rpi = struct.unpack_from("<QQqqBB", row)
            if side > 1 or rpi > 1:
                raise ValueError("unknown enum")
            result["trades"].append({"ts": ts, "exec_id": eid, "price": fixed(price, pe),
                                     "size": fixed(qty, se), "side": ("Buy", "Sell")[side], "isRPI": ("F", "T")[rpi]})
    if pos >= len(data) or pos + 1 + data[pos] != len(data):
        raise ValueError("invalid symbol size or trailing bytes")
    result["symbol"] = data[pos+1:].decode("utf-8")
    return result


def xml_layout(raw):
    if "<!DOCTYPE" in raw or "<!ENTITY" in raw:
        raise ValueError("unsafe XML")
    root = ET.fromstring(raw)
    types = {x.attrib["name"]: x for x in root.find("types")}
    widths = {"uint8": 1, "int8": 1, "char": 1, "uint16": 2, "int16": 2,
              "uint32": 4, "int32": 4, "uint64": 8, "int64": 8}
    def width(t):
        el = types[t]
        return widths[el.attrib.get("primitiveType", el.attrib.get("encodingType"))] * int(el.attrib.get("length", "1"))
    def fixed_fields(el):
        return sum(width(x.attrib["type"]) for x in el.findall("field"))
    return {"version": int(root.attrib["version"]), "schema_id": int(root.attrib["id"]),
            "byte_order": root.attrib["byteOrder"], "templates": [
                {"id": int(m.attrib["id"]), "name": m.attrib["name"], "root_bytes": fixed_fields(m),
                 "groups": [{"name": g.attrib["name"], "entry_bytes": fixed_fields(g)} for g in m.findall("group")]}
                for m in root.findall("{http://fixprotocol.io/2016/sbe}message")]}


def audit(root):
    docs = loads((root / "protocols.json").read_text(encoding="utf-8"))
    layout = xml_layout((root / "sbe-current.xml").read_text(encoding="utf-8"))
    ws, sbe = [], []
    for doc in docs:
        if doc["legacy"] or "/websocket" not in doc["source"]:
            continue
        for i, ex in enumerate(doc["examples"]):
            if ex.get("parsed_format") == "json":
                v = ex["parsed_json"]
                fields = {k: v[k] for k in ("op", "event", "action") if isinstance(v, dict) and k in v}
                ws.append({"source": doc["source"], "example_index": i, "section": ex["section"], "message_fields": fields})
            if "/sbe/" not in doc["source"] or "Raw Binary" not in " ".join(ex["section"]):
                continue
            data = frame(ex["payload"])
            decoded = decode_documented_sample(data)
            expected = next(x["parsed_json"] for x in doc["examples"] if x["section"][-1:] == ["Decoded JSON"])
            issues = compare(decoded, expected)
            # Отдельно отмечаем поля, которых в данном layout нет. Старый
            # пример не может служить доказательством структуры v5.
            if decoded["header"]["template_id"] == 1002:
                issues += [{"field": "/"+k, "kind": "not_present_in_sample_layout"} for k in ("sts", "category") if k in expected]
            if decoded["header"]["template_id"] == 1003:
                issues += [{"field": "/trades/0/"+k, "kind": "not_present_in_sample_layout"} for k in ("sts", "category") if k in expected["trades"][0]]
            sbe.append({"source": doc["source"], "frame_hex": data.hex(), "frame_bytes": len(data),
                        "header": decoded["header"], "matches_current_version": decoded["header"]["version"] == layout["version"],
                        "issues": issues, "production_fixture_approved": False})
    report = {"current_xml": layout, "ws_example_count": len(ws), "ws_examples": ws,
              "binary_samples": sbe, "live_mcp_tools_verified": False}
    write_json(root / "protocol-audit.json", report)
    return report


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root", nargs="?", type=Path, default=ROOT)
    report = audit(p.parse_args().root)
    print(f"WS JSON examples: {report['ws_example_count']}; SBE binary samples: {len(report['binary_samples'])}")
