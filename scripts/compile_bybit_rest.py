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


def market_result(name, categories):
    text = {"type": "string"}
    integer = {"type": "integer"}
    category = {"type": "string", "enum": categories}

    def array(items):
        return {"type": "array", "items": items}

    def record(strings="", **typed):
        properties = {**{key: text for key in strings.split()}, **typed}
        return {"type": "object", "properties": properties, "required": list(properties)}

    def listing(item, **fields):
        return record(list=array(item), **fields)

    if name in ("index-kline", "mark-kline", "premium-index-kline"):
        candle = {**array(text), "minItems": 5, "maxItems": 5}
        return listing(candle, symbol=text, category=category)
    if name in ("full-ob", "rpi-orderbook"):
        width = 2 if name == "full-ob" else 3
        levels = array({**array(text), "minItems": width, "maxItems": width})
        return record("s", a=levels, b=levels, ts=integer, u=integer, seq=integer, cts=integer)
    if name == "adl-alert":
        result = listing(record("coin symbol balance maxBalance insurancePnlRatio pnlRatio "
                                "adlTriggerThreshold adlStopRatio"))
        result["properties"].update(updateTime=text, updatedTime=text)
        result["anyOf"] = [{"required": [key]} for key in ("updateTime", "updatedTime")]
        return result
    if name == "corporate-action":
        def split(direction):
            return {"properties": {"actionType": {"const": direction + "Split"},
                                   "details": record("splitFactor", splitType={"const": direction.upper()})}}
        installment = record("status", installmentNo=integer, settlementTimeUtc=integer)
        dividend = record("dividendAmountPerShare dividendCurrency installmentAmountPerShare "
                          "installmentCoin", installmentCount=integer, firstSettlementTimeUtc=integer,
                          installments=array(installment))
        item = record("symbol baseCoin status actionType", effectiveTime=integer, details={"type": "object"})
        item["properties"]["category"] = category
        item["anyOf"] = [
            split("Forward"), split("Reverse"),
            {"properties": {"actionType": {"const": "Dividend"}, "details": dividend}},
        ]
        return listing(item, nextPageCursor=text)
    if name == "delivery-price":
        return listing(record("symbol deliveryPrice deliveryTime"), category=category, nextPageCursor=text)
    if name == "new-delivery-price":
        return listing(record("deliveryPrice deliveryTime"), category=category)
    if name == "fee-group-info":
        rates = record(pro=array(record("level takerFeeRate makerFeeRate")),
                       marketMaker=array(record("level makerRebate rpiMakerRebate")))
        return listing(record("groupName updateTime", weightingFactor=integer, symbolsNumbers=integer,
                              symbols=array(text), feeRates=rates))
    if name == "history-fund-rate":
        return listing(record("symbol fundingRate fundingRateTimestamp"), category=category)
    if name == "index-components":
        component = record("exchange spotPair equivalentPrice multiplier price weight")
        return record("indexName lastPrice updateTime", components=array(component))
    if name == "instrument-summary":
        item = record("symbol symbolType displayName baseCoin settleCoin fullName marketRegion "
                      "underlyingTicker qtyStep tickSize priceIndex deliveryTime")
        return listing(item, category=category, nextPageCursor=text)
    if name == "insurance":
        return listing(record("coin symbols balance value"), updatedTime=text)
    if name == "iv":
        return array(record("value time", period=integer))
    if name == "long-short-ratio":
        return listing(record("symbol buyRatio sellRatio timestamp"), nextPageCursor=text)
    if name == "open-interest":
        return listing(record("openInterest singleOpenInterest timestamp"), symbol=text,
                       category=category, nextPageCursor=text)
    if name == "option-base-coins":
        return listing(record("baseCoin quoteCoin settleCoin optionShowName", optionOnlineTime=integer,
                              hasSymbol={"enum": [0, 1]}, underlyingType={"enum": [0, 1, 2, 3, 4]}))
    if name == "order-price-limit":
        return record("symbol buyLmt sellLmt ts")
    if name == "risk-limit":
        # Official table uses numbers, the inverse example uses decimal strings.
        margin = {"anyOf": [text, {"type": "number"}]}
        item = record("symbol riskLimitValue maxLeverage mmDeduction", id=integer,
                      maintenanceMargin=margin, initialMargin=margin, isLowestRisk={"enum": [0, 1]})
        result = listing(item, category=category)
        result["properties"]["nextPageCursor"] = text
        result["anyOf"] = [{"properties": {"category": {"const": "inverse"}}},
                           {"required": ["nextPageCursor"]}]
        return result
    raise ValueError(f"unreviewed market result: {name}")


def market_operation(name, decision, review, kline):
    fields = decision["fields"]
    categories = decision.get("categories", [])
    period = {"type": "string", "enum": ["5min", "15min", "30min", "1h", "4h", "1d"]}
    timestamp = ({"type": "string", "minLength": 1, "maxLength": 20}
                 if name == "long-short-ratio" else {"type": "integer", "minimum": 0})
    limit = {"type": "integer", "minimum": 1}
    if "max_limit" in decision:
        limit["maximum"] = decision["max_limit"]
    definitions = {
        "category": {"type": "string", "enum": categories},
        "interval": kline["request"]["properties"]["interval"],
        "period": {"type": "integer", "minimum": 1} if name == "iv" else period,
        "intervalTime": period, "limit": limit,
        "cursor": {"type": "string", "minLength": 1, "maxLength": 512},
        "actionType": {"type": "string", "enum": ["ForwardSplit", "ReverseSplit", "Dividend"]},
        "productType": {"type": "string", "const": "contract"},
        "groupId": {"type": "string", "enum": ["1", "5", "6", "7", "9"]},
        "quoteCoin": {"type": "string", "enum": ["USD", "USDT"]},
        **{key: timestamp for key in ("start", "end", "startTime", "endTime")},
        **{key: {"type": "string", "minLength": 1, "maxLength": 256}
           for key in ("symbol", "coin", "baseCoin", "settleCoin", "symbolType", "marketRegion",
                       "indexName", "underlyingType")},
    }
    request = {"type": "object", "properties": {key: definitions[key] for key in fields},
               "required": decision["required"], "additionalProperties": False}
    pagination = "none"
    if "cursor" in fields:
        pagination = {"kind": "cursor", "request_parameter": "cursor",
                      "response_path": ["result", "nextPageCursor"]}
        if name == "risk-limit":
            pagination["disabled_when"] = {"parameter": "category", "value": "inverse"}
            request["not"] = {"required": ["cursor"], "properties": {"category": {"const": "inverse"}}}
    elif "start" in fields or "startTime" in fields:
        pagination = "time_range"
    if name == "delivery-price":
        request["anyOf"] = [{"not": {"required": ["baseCoin"]}},
                            {"properties": {"category": {"const": "option"}}}]
    if name == "mark-kline":
        request["anyOf"] = [{"properties": {"category": {"enum": ["linear", "inverse"]}}},
                            {"properties": {"limit": {"maximum": 500}}}]
    return {
        "page": f"v5.market.{name}", "route": f'GET /v5/market/{decision["path"]}',
        "mdx_sha256": decision["mdx_sha256"], "access": review["access"],
        "status": review["status"], "access_evidence": decision["evidence"],
        "pagination": pagination, "request": request, "result": market_result(name, categories),
    }


def source_fixture(page, properties, method, path):
    page_id = page["id"]
    http, = [e["body"].splitlines() for e in page["examples"] if e["language"] == "http"]
    check(len(http) == 2 and http[1] in ("Host: api.bybit.com", "Host: api-testnet.bybit.com"),
          f"unexpected public fixture headers: {page_id}")
    query = http[0]
    responses = [e["body"] for e in page["examples"] if e["language"] == "json"]
    if page_id == "v5.market.corporate-action":
        response, dividend = responses
        check(json.loads(dividend, object_pairs_hook=unique_object)["result"]["list"][0]["actionType"] == "Dividend",
              "unexpected second corporate action example")
    else:
        response, = responses
    if page_id == "v5.market.adl-alert":
        query = query.replace("/adlAlert&symbol=", "/adlAlert?symbol=")
    elif page_id == "v5.market.rpi-orderbook":
        query = query.replace("BTCUSDT HTTP/", "BTCUSDT&limit=1 HTTP/")
    elif page_id == "v5.market.full-ob":
        response = response.replace("],...", "],")
    elif page_id == "v5.market.risk-limit":
        response = response.replace("},\n        ....", "}")
    verb, target, version = query.split()
    parsed = urlsplit(target)
    check(verb == method and parsed.path == path and version == "HTTP/1.1", "fixture request identity")
    params = {}
    for key, value in parse_qsl(parsed.query, strict_parsing=True):
        check(key in properties and key not in params, "unreviewed fixture parameter")
        params[key] = int(value) if properties[key]["type"] == "integer" else value
    envelope = json.loads(response, object_pairs_hook=unique_object)
    check(type(envelope["retCode"]) is int and envelope["retCode"] == 0 and
          isinstance(envelope["retMsg"], str) and "result" in envelope,
          f"source example is not a success: {page_id}")
    return params, response.rstrip() + "\n"


def compile_operation(row, pages, routes, date, limits):
    page_id = row["page"]
    page = pages[page_id]
    method, path = row["route"].split()
    check(page["endpoints"] == [{"method": method, "path": path}] and routes[row["route"]] == [page_id],
          f"unreviewed route change: {page_id}")
    if "mdx_sha256" in row:
        url = "https://bybit-exchange.github.io/docs/" + page_id.replace(".", "/")
        check(page["sha256"] == row["mdx_sha256"] and page["source_url"] == url and
              page["auth_evidence"] == "not-observed" and row["access"] == "public_read" and
              path.startswith("/v5/market/"), f"unreviewed market page: {page_id}")
    else:
        check(digest(page) == row["source_sha256"], f"unreviewed page change: {page_id}")
    private = row["access"] == "signed_read"
    safe_post = private and method == "POST" and path in ("/v5/fgridbot/validate", "/v5/fgridbot/detail")
    check((method == "GET" or safe_post) and row["access"] in ("public_read", "signed_read") and row["access_evidence"],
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
        check(set(required) <= params.keys(), f"incomplete public fixture: {page_id}")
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
    if page_id == "v5.market.iv":
        success["properties"]["category"] = {"type": "string", "const": "option"}
        success["required"] = ["retCode", "retMsg", "category", "result"]
    if page_id == "v5.account.account-info":
        # The documented example and the mainnet response omit this metadata.
        success["required"] = ["retCode", "retMsg", "result"]
    descriptor = {
        "id": op_id, "profile": "v5", "kind": "rest", "method": method, "path": path,
        "auth": "bybit-rest-v5" if private else "none",
        "permissions": [row["permission"]] if private else [], "effect": "read",
        "parameters": [{"name": key, "in": "body" if safe_post else "query"} for key in documented],
        "request_schema": request_name,
        "response_variants": {"success": response_name, "exchange_error": "rest-error.json"},
        "rate_limits": [{
            "group": op_id if private else f"local.{op_id}",
            "scope": "uid" if private else "ip",
            "max": row["uid_limit"] if private else 10, "weight": 1, "window_ms": 1000,
        }],
        "retry": "none" if safe_post else "safe_read",
        "pagination": row["pagination"], "source": page["source_url"], "verified_at": date,
    }
    status = row["status"]
    expected = "READY" if private or "mdx_sha256" in row else "LIVE_VERIFIED"
    check(status == expected, f"status does not match evidence: {page_id}")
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
    check(manifest["coverage"] == "coverage.json", "unreviewed coverage output")
    routes = source_index(corpus, review)
    check(review["revision"] == manifest["revision"] and review["format"] == 1,
          "Bybit review revision mismatch")
    pages = {}
    for group in ("v5-market", "v5-account", "v5-user", "v5-position", "v5-order", "v5-asset", "v5-bot", "v5-rate-limit"):
        source = load(corpus / f"groups/{group}.json")
        if group == "v5-market":
            check(digest(source) == review["market_review"]["group_sha256"],
                  "Bybit market corpus changed without review")
        check(source["source_commit"] == PIN, "source group revision mismatch")
        pages.update({p["id"]: p for p in source["pages"]})
    policy = pages["v5.rate-limit.rate-limit"]
    check(digest(policy) == review["rate_limit_source_sha256"], "Bybit rate-limit source changed without review")
    limits = {}
    for table in policy["other_tables"]:
        for row in table["rows"]:
            path = next((cell for cell in row if re.fullmatch(r"/v5/(user|account|position|order|execution|asset/transfer|fgridbot)/[a-z-]+", cell)), None)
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
    market = review["market_review"]
    rows = [(row, row.get("reviewed_at", review["reviewed_at"])) for row in review["operations"]]
    check(all("source_sha256" in row and "mdx_sha256" not in row for row, _ in rows),
          "missing original review digest")
    kline, = [row for row, _ in rows if row["page"] == "v5.market.kline"]
    rows.extend((market_operation(name, decision, market, kline), market["reviewed_at"])
                for name, decision in market["pages"].items())
    market_pages = {key for key in pages if key.startswith("v5.market.")}
    reviewed = {row["page"] for row, _ in rows if row["access"] == "public_read"}
    for op in legacy:
        page_id, = routes[route(op)]
        check(pages[page_id]["source_url"] == op["source"], "legacy market source mismatch")
        reviewed.add(page_id)
    check(len(market_pages) == 26 and reviewed == market_pages, "incomplete market review")
    for row, date in rows:
        check(row["route"] in routes and row["route"] not in used, "duplicate or unknown runtime route")
        used.add(row["route"])
        op, status, schemas, fixtures = compile_operation(row, pages, routes, date, limits)
        (public if op["auth"] == "none" else signed).append(op)
        coverage.append(status)
        for name, schema in schemas.items():
            check(name in manifest["schemas"] and bybit / "schemas" / name not in output,
                  f"unregistered or duplicate schema: {name}")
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
    header.extend(["    };", "    struct SignedRead {const char* id;const char* path;const char* permission;catalog::Method method;};",
                   "    inline constexpr SignedRead signed_reads[]{"])
    header.extend(f'        {{"{op["id"]}","{op["path"]}","{op["permissions"][0]}",catalog::Method::{op["method"].lower()}}},' for op in signed)
    header.extend(["    };", "}"])
    check(manifest["operations"] == ["rest/v5/market.json", OPERATIONS, ACCOUNT_OPERATIONS],
          "unreviewed operation manifest")
    output[bybit / OPERATIONS] = render(public)
    output[bybit / ACCOUNT_OPERATIONS] = render(signed)
    output[bybit / manifest["coverage"]] = render(coverage)
    output[root / HEADER] = "\n".join(header) + "\n"
    if generate:
        root_resolved = root.resolve()
        for path in output:
            rel = path.relative_to(root)
            current = root
            for part in rel.parts:
                current = current / part
                check(not current.is_symlink(), f"unsafe symlink REST output path: {rel}")
            check(path.resolve().is_relative_to(root_resolved), "unsafe REST output path")
    for path, content in output.items():
        if generate:
            if path.is_file() and path.read_bytes() == content.encode():
                continue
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
