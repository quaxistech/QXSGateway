#!/usr/bin/env python3
"""Extract the current Bybit documentation corpus.

Source is the official bybit-exchange/docs checkout. Old trading APIs, abandoned
pages, legacy loan routes and sections hidden from the published sidebar are
recorded as exclusions, not as active contracts.
"""
import hashlib
import json
import re
from pathlib import Path

DOCS = Path("/tmp/opencode/bybit-docs")
OUT = Path("exchanges/bybit/research/contracts")
COMMIT = "521b73510c16d4ae8ab4d3405514e9076109cbfd"
COMMIT_TIME = "2026-12-18T16:15:02+08:00"
SITE = "https://bybit-exchange.github.io/docs/"

EXCLUDE_PREFIXES = (
    "docs/v5/abandon/",
    "docs/v5/crypto-loan/",
    "docs/v5/stocks/",
    "docs/v5/spread/",
    "docs/v5/websocket/system/",
    "docs/v3/",
    "docs/api-explorer/",
)
EXCLUDE_SUFFIXES = (".dep",)
REFERENCE_FILES = {
    "docs/v5/guide.mdx",
    "docs/v5/intro.mdx",
    "docs/v5/enum.mdx",
    "docs/v5/error.mdx",
    "docs/v5/acct-mode.mdx",
    "docs/v5/copytrade.mdx",
    "docs/v5/smp.mdx",
    "docs/v5/demo.mdx",
    "docs/v5/announcement.mdx",
    "docs/v5/tradfi-integration.mdx",
    "docs/faq.mdx",
    "docs/changelog/v5.mdx",
    "docs/p2p/guide.mdx",
    "docs/p2p/rate-limit.mdx",
    "docs/fix-api/guide.mdx",
    "docs/v5/rate-limit/rate-limit.mdx",
    "docs/v5/rate-limit/rules-for-vips.mdx",
    "docs/v5/rate-limit/rules-for-pros/introduction.mdx",
    "docs/v5/websocket/wss-authentication.mdx",
    "docs/v5/sbe/sbe-basic-info.mdx",
    "docs/v5/rfq/basic-workflow.mdx",
    "docs/v5/event/introduction.mdx",
    "docs/institutional/dmm-listing/spot.mdx",
}
EXCLUDE_REASONS = {
    "docs/v5/abandon/": "Published V5 marks these routes abandoned or replaced.",
    "docs/v5/crypto-loan/": "Sidebar labels this family Crypto Loan (legacy); current family is v5/new-crypto-loan.",
    "docs/v5/stocks/": "Sidebar hides RWA Stocks until public release.",
    "docs/v5/spread/": "Spread Trading is commented out of the current sidebar.",
    "docs/v5/websocket/system/": "System WebSocket category is commented out of the current sidebar.",
    "docs/v3/": "Duplicate of the current tax pages under v5/tax; the tax product path still contains /v3/.",
    "docs/api-explorer/": "Generated explorer, not the normative MDX contract.",
}

FRONTMATTER = re.compile(r"\A---\n(.*?)\n---\n", re.S)
ENDPOINT = re.compile(r'<APIEndpoint\s+method="([A-Z]+)"\s+url="([^"]+)"\s*/>')
PLAIN_ENDPOINT = re.compile(r"^(GET|POST|PUT|PATCH|DELETE)\s+`([^`]+)`\s*$", re.M)
TOPIC = re.compile(r"\*\*Topic:\*\*\s*(?:<br/>)?\s*`([^`]+)`", re.I)
FIX_TYPE = re.compile(r"`([A-Za-z0-9_]+)`\s+[—-]\s+MsgType\s+`([^`]+)`")
ADMONITION = re.compile(r":::(info|caution|warning|note|tip|danger)([^\n]*)\n(.*?):::", re.S)
FENCE = re.compile(r"```([A-Za-z0-9_+-]*)\n(.*?)```", re.S)
TABLE = re.compile(r"(?:^\|.*\|\s*$\n){2,}", re.M)
HTML_TABLE = re.compile(r"<table\b.*?</table>", re.S | re.I)
HEADING = re.compile(r"^(#{2,4})\s+(.+?)\s*$", re.M)
SDK_LANGS = {"python", "py", "go", "java", "n4js", "javascript", "js", "node", "php", "csharp", "cs", "c#", "ruby", "shell", "bash"}


def reason_for(rel):
    for prefix, reason in EXCLUDE_REASONS.items():
        if rel.startswith(prefix):
            return reason
    if rel.endswith(".dep"):
        return "Filename marks the page deprecated."
    return "Outside the published current sidebar."


def included(rel):
    if rel.endswith(EXCLUDE_SUFFIXES) or rel.startswith(EXCLUDE_PREFIXES):
        return False
    return rel.startswith(("docs/v5/", "docs/p2p/", "docs/fix-api/", "docs/institutional/", "docs/faq.mdx", "docs/changelog/"))


def frontmatter(text):
    match = FRONTMATTER.match(text)
    data = {}
    if not match:
        return data, text
    for line in match.group(1).splitlines():
        if ":" in line:
            key, value = line.split(":", 1)
            data[key.strip()] = value.strip().strip('"')
    return data, text[match.end():]


def clean_mdx(text):
    text = re.sub(r"</?(Tabs|TabItem|Button|span|a|br|b|i|code|ul|li|p)\b[^>]*>", "", text)
    text = text.replace("<br/>", " ").replace("<br>", " ")
    text = re.sub(r"<APIEndpoint\s+[^>]*/>", "", text)
    text = re.sub(r"\n{3,}", "\n\n", text)
    return text.strip()


def markdown_table(block):
    rows = []
    for line in block.strip().splitlines():
        if not line.startswith("|"):
            continue
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if cells and set("".join(cells)) <= set("-: "):
            continue
        rows.append(cells)
    if len(rows) < 2:
        return None
    header, body = rows[0], rows[1:]
    return {"header": header, "rows": body}


def html_rows(table):
    rows = []
    for row in re.findall(r"<tr\b[^>]*>(.*?)</tr>", table, re.S | re.I):
        cells = [re.sub(r"<[^>]+>", "", cell) for cell in re.findall(r"<t[dh]\b[^>]*>(.*?)</t[dh]>", row, re.S | re.I)]
        cells = [re.sub(r"\s+", " ", cell).strip() for cell in cells]
        if any(cells):
            rows.append(cells)
    return rows


def examples(text):
    kept, sdk = [], []
    lines = text.splitlines()
    index = 0
    while index < len(lines):
        if not lines[index].startswith("```"):
            index += 1
            continue
        lang = lines[index][3:].strip()
        index += 1
        body = []
        while index < len(lines) and not lines[index].startswith("```"):
            body.append(lines[index])
            index += 1
        index += 1
        item = {"language": lang or "text", "body": "\n".join(body)}
        if lang.lower() in SDK_LANGS:
            sdk.append(item)
        else:
            kept.append(item)
    return kept, sdk


def sections(body):
    matches = list(HEADING.finditer(body))
    if not matches:
        return [{"heading": "", "level": 0, "body": body}]
    out = []
    if matches[0].start():
        out.append({"heading": "", "level": 0, "body": body[:matches[0].start()]})
    for index, match in enumerate(matches):
        end = matches[index + 1].start() if index + 1 < len(matches) else len(body)
        out.append({"heading": match.group(2).strip(), "level": len(match.group(1)), "body": body[match.end():end]})
    return out


def tables_near(text):
    found = []
    for block in TABLE.findall(text):
        parsed = markdown_table(block)
        if parsed:
            found.append(parsed)
    for table in HTML_TABLE.findall(text):
        rows = html_rows(table)
        if rows:
            found.append({"header": rows[0], "rows": rows[1:], "html": True})
    return found


def classify_tables(text):
    request, response, other = [], [], []
    parts = sections(text)
    for part in parts:
        name = part["heading"].lower()
        parsed = tables_near(part["body"])
        if "request parameter" in name or name == "request fields":
            request.extend(parsed)
        elif "response parameter" in name or name == "response fields":
            response.extend(parsed)
        else:
            other.extend(parsed)
    return request, response, other


def official_url(rel):
    stem = rel.removeprefix("docs/").removesuffix(".mdx")
    return SITE + stem


def topics_of(body):
    found = TOPIC.findall(body)
    found.extend(re.findall(r"Topic:\s*`([^`]+)`", body))
    for label, values in re.findall(r"\*\*[^*]*Topic:\*\*\s*`([^`]+)`(?:,\s*`([^`]+)`)*", body):
        found.extend(part for part in (label, values) if part)
    found.extend(re.findall(r"`((?:execution|order|position|wallet|greeks|dcp)(?:\.[a-z]+)?|insurance\.[A-Za-z]+|p2p_[a-z_]+)`", body))
    unique = []
    for topic in found:
        topic = topic.strip()
        if topic and topic not in unique:
            unique.append(topic)
    return unique


def page_record(path):
    rel = path.relative_to(DOCS).as_posix()
    raw = path.read_text(encoding="utf-8").replace("\r\n", "\n")
    meta, body = frontmatter(raw)
    request_tables, response_tables, other_tables = classify_tables(body)
    wire, sdk = examples(body)
    endpoints = [{"method": method, "path": url} for method, url in ENDPOINT.findall(raw)]
    endpoints.extend({"method": method, "path": url} for method, url in PLAIN_ENDPOINT.findall(body))
    unique = []
    seen = set()
    for item in endpoints:
        key = (item["method"], item["path"])
        if key not in seen:
            seen.add(key)
            unique.append(item)
    topics = topics_of(body) if "websocket" in rel or rel.startswith("docs/p2p/") else TOPIC.findall(body)
    fix = [{"name": name, "msg_type": msg} for name, msg in FIX_TYPE.findall(body)]
    if rel.startswith("docs/fix-api/") and rel != "docs/fix-api/guide.mdx" and not fix:
        match = re.search(r"`([A-Za-z0-9_]+) \(([A-Za-z0-9])\)`", body)
        if match:
            fix.append({"name": match.group(1), "msg_type": match.group(2)})
    notes = []
    for kind, extra, content in ADMONITION.findall(body):
        text = clean_mdx(content)
        if text:
            notes.append({"kind": kind, "title": extra.strip(), "text": text})
    signed = any("X-BAPI-API-KEY" in item["body"] or "X-BAPI-SIGN" in item["body"] for item in wire)
    kind = "reference"
    if unique:
        kind = "rest"
    elif topics:
        kind = "websocket"
    elif fix:
        kind = "fix"
    elif rel.startswith("docs/v5/websocket/") or "/websocket/" in rel:
        kind = "websocket"
    record = {
        "id": rel.removeprefix("docs/").removesuffix(".mdx").replace("/", "."),
        "title": meta.get("title") or path.stem,
        "sidebar_label": meta.get("sidebar_label", ""),
        "source_file": rel,
        "source_url": official_url(rel),
        "kind": kind,
        "endpoints": unique,
        "topics": topics,
        "fix_messages": fix,
        "auth_evidence": "signed-header-in-example" if signed else "not-observed",
        "request_parameters": request_tables,
        "response_parameters": response_tables,
        "other_tables": other_tables,
        "examples": wire,
        "sdk_examples_omitted": len(sdk),
        "notes": notes,
        "section_headings": [part["heading"] for part in sections(body) if part["heading"]],
    }
    if not wire and sdk:
        record["sdk_fallback_examples"] = sdk[:2]
        record["gaps"] = ["wire example absent; retained bounded SDK sample only"]
    else:
        record["gaps"] = []
    if unique and not any(item["language"] == "json" for item in wire):
        record["gaps"].append("no JSON response example")
    if unique and not any(item["language"] in {"http", "json", "text", ""} for item in wire):
        record["gaps"].append("no HTTP or JSON request example")
    record["sha256"] = hashlib.sha256(raw.encode()).hexdigest()
    return record


def group_of(record):
    parts = record["source_file"].removeprefix("docs/").split("/")
    if len(parts) == 1:
        return parts[0].removesuffix(".mdx")
    if parts[0] in {"p2p", "fix-api", "institutional"}:
        return parts[0]
    return "/".join(parts[:2]) if len(parts) > 2 else parts[0]


def main():
    global DOCS, OUT
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--docs", type=Path, default=DOCS)
    parser.add_argument("--out", type=Path, default=OUT)
    parser.add_argument("--commit", default=COMMIT)
    args = parser.parse_args()
    DOCS, OUT = args.docs, args.out
    head = __import__("subprocess").check_output(["git", "-C", str(DOCS), "rev-parse", "HEAD"], text=True).strip()
    if head != args.commit:
        raise SystemExit(f"docs checkout {head} != pinned {args.commit}")
    pages, excluded = [], []
    for path in sorted(DOCS.joinpath("docs").rglob("*")):
        if not path.is_file() or path.suffix != ".mdx":
            continue
        rel = path.relative_to(DOCS).as_posix()
        if not included(rel):
            if rel.endswith((".mdx", ".dep")):
                excluded.append({"source_file": rel, "reason": reason_for(rel)})
            continue
        if rel in REFERENCE_FILES or rel == "docs/v5/websocket/trade/guideline.mdx":
            pages.append(page_record(path) | {"role": "reference"})
        else:
            pages.append(page_record(path) | {"role": "contract"})
    groups = {}
    for record in pages:
        groups.setdefault(group_of(record), []).append(record)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "groups").mkdir(exist_ok=True)
    endpoint_index = []
    for name, records in sorted(groups.items()):
        slug = name.replace("/", "-")
        payload = {
            "schema_version": 1,
            "kind": "BYBIT_SOURCE_CONTRACTS",
            "group": name,
            "source_commit": COMMIT,
            "source_committed_at": COMMIT_TIME,
            "pages": records,
        }
        (OUT / "groups" / f"{slug}.json").write_text(json.dumps(payload, ensure_ascii=False, indent=1) + "\n")
        for record in records:
            if record["role"] != "contract":
                continue
            for endpoint in record["endpoints"]:
                endpoint_index.append({
                    "id": record["id"],
                    "title": record["title"],
                    "group": name,
                    "kind": "rest",
                    "method": endpoint["method"],
                    "path": endpoint["path"],
                    "source_url": record["source_url"],
                    "auth_evidence": record["auth_evidence"],
                    "request_parameter_tables": len(record["request_parameters"]),
                    "response_parameter_tables": len(record["response_parameters"]),
                    "examples": len(record["examples"]),
                    "gaps": record["gaps"],
                })
            for topic in record["topics"]:
                endpoint_index.append({
                    "id": record["id"], "title": record["title"], "group": name, "kind": "websocket",
                    "topic": topic, "source_url": record["source_url"], "examples": len(record["examples"]),
                    "gaps": record["gaps"],
                })
            for message in record["fix_messages"]:
                endpoint_index.append({
                    "id": record["id"], "title": record["title"], "group": name, "kind": "fix",
                    "message": message, "source_url": record["source_url"], "examples": len(record["examples"]),
                    "gaps": record["gaps"],
                })
    manifest = {
        "schema_version": 1,
        "kind": "BYBIT_SOURCE_CONTRACTS",
        "activated": False,
        "source_repository": "https://github.com/bybit-exchange/docs",
        "source_commit": COMMIT,
        "source_committed_at": COMMIT_TIME,
        "current_api": "V5",
        "groups": [{"group": name, "file": f"groups/{name.replace('/', '-')}.json", "pages": len(records),
                    "contracts": sum(row["role"] == "contract" for row in records)}
                   for name, records in sorted(groups.items())],
        "contract_pages": sum(row["role"] == "contract" for row in pages),
        "reference_pages": sum(row["role"] == "reference" for row in pages),
        "rest_endpoints": sum(1 for row in endpoint_index if row["kind"] == "rest"),
        "websocket_topics": sum(1 for row in endpoint_index if row["kind"] == "websocket"),
        "fix_messages": sum(1 for row in endpoint_index if row["kind"] == "fix"),
        "excluded_pages": len(excluded),
    }
    (OUT / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    (OUT / "endpoints.json").write_text(json.dumps(endpoint_index, ensure_ascii=False, indent=1) + "\n")
    (OUT / "exclusions.json").write_text(json.dumps({
        "schema_version": 1,
        "source_commit": COMMIT,
        "policy": "Only the published current V5 surface, plus current FIX and P2P product APIs. Old trading versions are not retained.",
        "records": excluded,
    }, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps({k: manifest[k] for k in ("contract_pages", "reference_pages", "rest_endpoints", "websocket_topics", "fix_messages", "excluded_pages")}, indent=2))
    gaps = [row for row in endpoint_index if row.get("gaps")]
    print("gapped", len(gaps))
    methods = {}
    for row in endpoint_index:
        if row["kind"] == "rest":
            methods.setdefault((row["method"], row["path"]), []).append(row["id"])
    dups = {f"{m} {p}": ids for (m, p), ids in methods.items() if len(ids) > 1}
    print("duplicate endpoints", len(dups))
    (OUT / "shared-paths.json").write_text(json.dumps({
        "schema_version": 1,
        "source_commit": COMMIT,
        "note": "Same method and path documented on more than one current page. Earn Advanced paths are product-specific pages, not interchangeable request schemas.",
        "records": [{"method": key.split(" ", 1)[0], "path": key.split(" ", 1)[1], "pages": ids} for key, ids in sorted(dups.items())],
    }, ensure_ascii=False, indent=2) + "\n")
    if gaps:
        raise SystemExit(f"unexpected example gaps: {len(gaps)}")


if __name__ == "__main__":
    main()
