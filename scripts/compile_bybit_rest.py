#!/usr/bin/env python3
"""Compile only explicitly reviewed Bybit V5 reads from the pinned corpus."""
import argparse
from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import re
from urllib.parse import parse_qsl, urlsplit


ROOT = Path(__file__).resolve().parents[1]
PIN = "521b73510c16d4ae8ab4d3405514e9076109cbfd"
LEDGER = "research/contracts/rest-execution-review.json"
OPERATIONS = "rest/v5/reviewed-market.json"
ACCOUNT_OPERATIONS = "rest/v5/reviewed-account.json"
HEADER = "src/exchanges/bybit/reviewed_rest.hpp"


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def unique_object(items):
    obj = dict(items)
    check(len(obj) == len(items), "duplicate JSON key")
    return obj


def load(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object)


def render(value):
    return json.dumps(value, ensure_ascii=False, indent=2) + "\n"


def digest(value):
    canonical = json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
    return sha256(canonical.encode()).hexdigest()


def route(record):
    return f'{record["method"]} {record["path"]}'


def source_index(corpus, decisions):
    manifest = load(corpus / "manifest.json")
    shared = load(corpus / "shared-paths.json")
    check(manifest["source_commit"] == shared["source_commit"] == decisions["source_commit"] == PIN
          and manifest["activated"] is False, "Bybit source pin/activation mismatch")
    entries = [item for item in load(corpus / "endpoints.json") if item["kind"] == "rest"]
    routes = defaultdict(list)
    for entry in entries:
        routes[route(entry)].append(entry["id"])
    check(len(entries) == manifest["rest_endpoints"], "REST index count differs from source manifest")
    duplicates = {key: sorted(pages) for key, pages in routes.items() if len(pages) > 1}
    declared = {route(row): sorted(row["pages"]) for row in shared["records"]}
    check(len(declared) == len(shared["records"]) and duplicates == declared,
          "shared-path list differs from REST index")
    held = decisions["deferred_shared_routes"]
    check(set(held) == set(duplicates) and all(held.values()), "missing shared-path disposition")
    return routes


def source_fixture(page, properties, method, path):
    # These three reviewed pages have one HTTP and one JSON example each.
    # Refuse to silently choose between variants if the pinned page changes.
    query, = [e["body"].splitlines()[0] for e in page["examples"] if e["language"] == "http"]
    response, = [e["body"] for e in page["examples"] if e["language"] == "json"]
    verb, target, version = query.split()
    parsed = urlsplit(target)
    check(verb == method and parsed.path == path and version == "HTTP/1.1", "fixture request identity")
    params = {}
    for key, value in parse_qsl(parsed.query, strict_parsing=True):
        check(key in properties and key not in params, "unreviewed fixture parameter")
        params[key] = int(value) if properties[key]["type"] == "integer" else value
    envelope = json.loads(response, object_pairs_hook=unique_object)
    check(envelope["retCode"] == 0, "source example is not a success")
    return params, response.rstrip() + "\n"


def compile_operation(row, pages, routes, date, limits):
    page_id = row["page"]
    page = pages[page_id]
    method, path = row["route"].split()
    check(page["endpoints"] == [{"method": method, "path": path}] and routes[row["route"]] == [page_id]
          and digest(page) == row["source_sha256"], f"unreviewed page or route change: {page_id}")
    private = row["access"] == "signed_read"
    check(method == "GET" and row["access"] in ("public_read", "signed_read") and row["access_evidence"],
          f"no approved read decision: {page_id}")
    if private:
        check(page["auth_evidence"] == "signed-header-in-example" and path in limits and
              row["uid_limit"] == limits[path], f"unreviewed signing or UID limit: {page_id}")
    request = row["request"]
    documented = {}
    for table in page["request_parameters"]:
        for name, required, kind, _ in table["rows"]:
            field = re.match(r"\[([^]]+)]", name)
            name = field[1] if field else name
            documented[name] = (kind, "true" in required)
    properties = request["properties"]
    required = request["required"]
    check(request["type"] == "object" and request["additionalProperties"] is False and
          documented == {key: (schema["type"], key in required) for key, schema in properties.items()},
          f"reviewed request fields differ from the source: {page_id}")
    if private:
        params, response = row["synthetic_fixture"]["params"], render(row["synthetic_fixture"]["response"])
    else:
        params, response = source_fixture(page, properties, method, path)
    op_id = f"bybit.{page_id}"
    name = page_id.rsplit(".", 1)[-1]
    request_name, response_name = f"{name}-request.json", f"{name}-success.json"
    success = {
        "type": "object",
        "properties": {
            "retCode": {"type": "integer", "const": 0},
            "retMsg": {"type": "string"},
            "result": row["result"],
            "retExtInfo": {"type": "object"},
            "time": {"type": "integer", "minimum": 1},
        },
        "required": ["retCode", "retMsg", "result", "retExtInfo", "time"],
        "additionalProperties": True,
    }
    descriptor = {
        "id": op_id, "profile": "v5", "kind": "rest", "method": method, "path": path,
        "auth": "bybit-rest-v5" if private else "none",
        "permissions": [row["permission"]] if private else [], "effect": "read",
        "parameters": [{"name": key, "in": "query"} for key in documented],
        "request_schema": request_name,
        "response_variants": {"success": response_name, "exchange_error": "rest-error.json"},
        "rate_limits": [{
            "group": op_id if private else f"local.{op_id}",
            "scope": "uid" if private else "ip",
            "max": row["uid_limit"] if private else 10, "weight": 1, "window_ms": 1000,
        }],
        "retry": "safe_read", "pagination": row["pagination"], "source": page["source_url"], "verified_at": date,
    }
    status = row["status"]
    check(status == ("READY" if private else "LIVE_VERIFIED"), f"status does not match evidence: {page_id}")
    coverage = {key: descriptor[key] for key in ("id", "source", "verified_at")}
    coverage.update(status=status, reason=row["access_evidence"])
    return descriptor, coverage, {request_name: request, response_name: success}, {
        f"{name}.request.json": render(params), f"{name}.success.json": response,
    }


def compile_catalog(root=ROOT, generate=False):
    bybit = root / "exchanges/bybit"
    corpus = bybit / "research/contracts"
    review = load(bybit / LEDGER)
    manifest = load(bybit / "manifest.json")
    routes = source_index(corpus, review)
    check(review["revision"] == manifest["revision"] and review["format"] == 1,
          "Bybit review revision mismatch")
    pages = {}
    for group in ("v5-market", "v5-account", "v5-user", "v5-rate-limit"):
        source = load(corpus / f"groups/{group}.json")
        check(source["source_commit"] == PIN, "source group revision mismatch")
        pages.update({p["id"]: p for p in source["pages"]})
    policy = pages["v5.rate-limit.rate-limit"]
    check(digest(policy) == review["rate_limit_source_sha256"], "Bybit rate-limit source changed without review")
    limits = {}
    for table in policy["other_tables"]:
        for row in table["rows"]:
            path = next((cell for cell in row if re.fullmatch(r"/v5/(user|account)/[a-z-]+", cell)), None)
            frequency = next((m for cell in row if (m := re.fullmatch(r"(\d+)(?: req)?/s", cell))), None)
            if path and frequency:
                limits[path] = int(frequency[1])
    legacy = load(bybit / "rest/v5/market.json")
    check([op["id"] for op in legacy] == [r["id"] for r in review["existing_coverage"]],
          "existing Bybit contracts changed without review")
    for op, row in zip(legacy, review["existing_coverage"], strict=True):
        names = [op["request_schema"], *op["response_variants"].values()]
        schemas = {name: load(bybit / "schemas" / name) for name in sorted(set(names))}
        check(op["source"] == row["source"] and op["verified_at"] == row["verified_at"] and
              row["status"] == "LIVE_VERIFIED" and digest(op) == row["descriptor_sha256"] and
              {name: digest(schema) for name, schema in schemas.items()} == row["schema_sha256"],
              "existing Bybit contract changed without review: " + op["id"])
        row["_schemas"] = schemas
    used = {route(op) for op in legacy}
    profile, = load(bybit / manifest["profiles"])
    check(digest(profile) == review["profile_sha256"], "Bybit profile changed without review")
    error_doc = load(bybit / manifest["errors"])
    check(digest(error_doc) == review["errors_sha256"], "Bybit errors changed without review")
    error_schema = load(bybit / "schemas/rest-error.json")
    check(digest(error_schema) == review["error_schema_sha256"], "Bybit error schema changed without review")

    coverage_fields = ("id", "status", "source", "verified_at", "reason")
    public, signed, output = [], [], {}
    coverage = [{key: row[key] for key in coverage_fields} for row in review["existing_coverage"]]
    header = [
        "// Generated by scripts/compile_bybit_rest.py. DO NOT EDIT.",
        "#pragma once", '#include "catalog/catalog.hpp"', "#include <string_view>",
        "namespace quaxis::gateway::bybit {",
        f'    inline constexpr std::string_view revision="{review["revision"]}";',
        "    inline void apply_rest_review(catalog::Trust& trust) {",
        f'        trust.reviewed_errors_sha256="{digest(error_doc)}";',
    ]
    for op, row in zip(legacy, review["existing_coverage"], strict=True):
        hashes = ",".join(f'{{"{name}","{digest(schema)}"}}' for name, schema in sorted(row["_schemas"].items()))
        header.append(f'        trust.reviewed.emplace("{op["id"]}",catalog::ReviewedOperation'
                      f'{{catalog::Coverage::live_verified,"{digest(op)}","{digest(profile)}",{{{hashes}}}}});')
    for row in review["operations"]:
        check(row["route"] in routes and row["route"] not in used, "duplicate or unknown runtime route")
        used.add(row["route"])
        op, status, schemas, fixtures = compile_operation(row, pages, routes, review["reviewed_at"], limits)
        (public if op["auth"] == "none" else signed).append(op)
        coverage.append(status)
        for name, schema in schemas.items():
            check(name in manifest["schemas"] and bybit / "schemas" / name not in output, "unregistered or duplicate schema")
            output[bybit / "schemas" / name] = render(schema)
        for name, raw in fixtures.items():
            output[bybit / "examples" / name] = raw
        schema_trust = {**schemas, "rest-error.json": error_schema}
        hashes = ",".join(f'{{"{n}","{digest(s)}"}}' for n, s in sorted(schema_trust.items()))
        enum_status = "live_verified" if status["status"] == "LIVE_VERIFIED" else "ready"
        header.append(f'        trust.reviewed.emplace("{op["id"]}",catalog::ReviewedOperation'
                      f'{{catalog::Coverage::{enum_status},"{digest(op)}","{digest(profile)}",{{{hashes}}}}});')
    header.extend(["    }", "    inline constexpr std::string_view public_reads[]{"])
    header.extend(f'        "{op["id"]}",' for op in public)
    header.extend(["    };", "    struct SignedRead {const char* id;const char* path;const char* permission;};",
                   "    inline constexpr SignedRead signed_reads[]{"])
    header.extend(f'        {{"{op["id"]}","{op["path"]}","{op["permissions"][0]}"}},' for op in signed)
    header.extend(["    };", "}"])
    check(manifest["operations"] == ["rest/v5/market.json", OPERATIONS, ACCOUNT_OPERATIONS],
          "unreviewed operation manifest")
    output[bybit / OPERATIONS] = render(public)
    output[bybit / ACCOUNT_OPERATIONS] = render(signed)
    output[bybit / manifest["coverage"]] = render(coverage)
    output[root / HEADER] = "\n".join(header) + "\n"
    for path, content in output.items():
        if generate:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        else:
            check(path.is_file() and path.read_text(encoding="utf-8") == content,
                  f"generated artifact differs: {path.relative_to(root)}")
    return len(routes), len(public), len(signed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generate", action="store_true")
    args = parser.parse_args()
    try:
        routes, public, signed = compile_catalog(generate=args.generate)
        print(f"Bybit V5: {routes} indexed REST routes, {public} reviewed public and {signed} signed contracts; "
              "7 shared routes deferred")
        return 0
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.exit(1, f"Bybit review compiler: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
