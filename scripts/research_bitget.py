#!/usr/bin/env python3
"""Сбор доказательств из официальной документации Bitget. Не исполняет API.

Это инструмент разработки, не runtime-зависимость Gateway и не генератор
разрешений. Любая найденная операция остаётся кандидатом до проверки человеком.
"""
from __future__ import annotations

import argparse
import csv
import xml.etree.ElementTree as ET
from collections import defaultdict, deque
from dataclasses import dataclass, field
from datetime import datetime, timezone
from decimal import Decimal
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urljoin, urlsplit, urlunsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener
from urllib.robotparser import RobotFileParser

ROOT = Path(__file__).resolve().parents[1]
HOST = "www.bitget.com"
UA = "QXSGateway-Documentation-Research/1.0"
MAX_BYTES = 16 * 1024 * 1024
MAX_NODES = 250_000
MAX_DEPTH = 256
METHOD = r"GET|POST|PUT|PATCH|DELETE|HEAD|OPTIONS"
# Идентификатор извлекается только из заголовка HTTP Request, не из curl,
# описания другого метода, query string или примера ответа.
ENDPOINT = re.compile(r"(?<!\w)(" + METHOD + r")\s*(?:https://[a-zA-Z0-9.-]+\s*)?(/api/[A-Za-z0-9_./{}-]+)(?=$|\s|[?#,;)])")
RATE = re.compile(r"(?i)\b(?:rate|frequency)\s+limit\s*[:：]\s*([^\n]+)")
PERMISSION = re.compile(r"(?i)\bpermission\s*[:：]\s*([^\n]+)")
PAGE_WORDS = re.compile(r"(?i)\b(cursor|idLessThan|pageSize|pageNo|pageNum|pageIndex|limit|startTime|endTime|pagination|nextPage|hasNext|endId|lastId|nextCursor)\b")
FIN_WORDS = re.compile(r"(?i)(price|qty|quantity|amount|size|precision|multiplier|leverage|notional|minimum|maximum|tick|step|scale|fee|margin|rate|\bmin\b|\bmax\b)")
VOID = set("area base br col embed hr img input link meta param source track wbr".split())
SKIP = {"script", "style", "noscript", "svg", "template"}
BLOCK_TAGS = {"p", "li", "pre", "table", "h1", "h2", "h3", "h4", "h5", "h6", "br"}


def utc_now():
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def canonical(base, href):
    """Только официальные страницы документации, не торговые API."""
    try:
        u = urlsplit(urljoin(base, href))
        if u.scheme != "https" or u.netloc != HOST:
            return None
        p = u.path.rstrip("/")
        if not (p.startswith(("/docs/", "/legacy-docs/")) or
                re.fullmatch(r"/support/articles/[0-9]+", p)):
            return None
        if "%" in p or "\\" in p or any(x in (".", "..") for x in p.split("/")):
            return None
        return urlunsplit((u.scheme, u.netloc, p, "", ""))
    except ValueError:
        return None


@dataclass(slots=True)
class Node:
    tag: str
    attrs: dict[str, str] = field(default_factory=dict)
    parts: list[Node | str] = field(default_factory=list)


class Tree(HTMLParser):
    """Не исполняет JS. Ограничения защищают локальный анализатор от HTML-бомб."""
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.root = Node("document")
        self.stack = [self.root]
        self.count = 0

    def handle_starttag(self, tag, attrs):
        self.count += 1
        if self.count > MAX_NODES or len(self.stack) > MAX_DEPTH:
            raise ValueError("HTML structural limit")
        node = Node(tag, {k: v or "" for k, v in attrs})
        self.stack[-1].parts.append(node)
        if tag not in VOID:
            self.stack.append(node)

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        if tag not in VOID:
            self.handle_endtag(tag)

    def handle_endtag(self, tag):
        for i in range(len(self.stack) - 1, 0, -1):
            if self.stack[i].tag == tag:
                del self.stack[i:]
                break

    def handle_data(self, data):
        self.stack[-1].parts.append(data)


def tree(html):
    parser = Tree()
    parser.feed(html)
    parser.close()
    return parser.root


def walk(node):
    if node.tag in SKIP:
        return
    yield node
    for part in node.parts:
        if isinstance(part, Node):
            yield from walk(part)


def raw_text(node):
    if node.tag in SKIP:
        return ""
    if node.tag == "br":
        return "\n"
    return "".join(raw_text(x) if isinstance(x, Node) else x for x in node.parts)


def clean(value):
    return " ".join(value.replace("\u200b", "").split())


def rows(table):
    out = []
    for row in walk(table):
        if row.tag == "tr":
            cells = [clean(raw_text(x)) for x in row.parts if isinstance(x, Node) and x.tag in ("th", "td")]
            if cells:
                out.append(cells)
    return out


def blocks(node):
    """Сохраняет порядок заголовков, таблиц и примеров, включая варианты ответа.
    Не превращает пример одного объекта в нормативную JSON Schema.
    """
    if node.tag in SKIP or node.tag in {"nav", "aside", "footer", "header", "button"}:
        return
    if node.tag == "table":
        yield {"kind": "table", "rows": rows(node)}
        return
    if node.tag == "pre":
        yield {"kind": "example", "text": raw_text(node)}
        return
    if node.tag in {"h1", "h2", "h3", "h4", "h5", "h6"}:
        value = clean(raw_text(node))
        if value:
            yield {"kind": "heading", "level": int(node.tag[1]), "text": value}
        return
    # Inline-разметка внутри абзаца/ячейки не разделяет имя параметра.
    if node.tag in {"p", "li"} and not any(x.tag in BLOCK_TAGS - {"br"} for x in walk(node) if x is not node):
        value = clean(raw_text(node))
        if value:
            yield {"kind": "text", "text": value}
        return
    inline = []
    for part in node.parts:
        if isinstance(part, str):
            inline.append(part)
            continue
        if part.tag in {"span", "a", "strong", "b", "em", "i", "code", "small", "label", "br", "sup", "sub"} and not any(x.tag in BLOCK_TAGS - {"br"} for x in walk(part)):
            inline.append(raw_text(part))
            # Соседние span в новой документации могут быть отдельными
            # колонками. Пробел не меняет точные значения в <pre>.
            inline.append(" ")
        else:
            value = clean("".join(inline))
            if value:
                yield {"kind": "text", "text": value}
            inline.clear()
            yield from blocks(part)
    value = clean("".join(inline))
    if value:
        yield {"kind": "text", "text": value}


def article(root):
    nodes = list(walk(root))
    # Docusaurus: article; новый сайт может отдавать main без article.
    return next((x for x in nodes if x.tag == "article"), None) or next((x for x in nodes if x.tag == "main"), None) or next((x for x in nodes if x.tag == "body"), root)


def page_links(root, url):
    result = set()
    for x in walk(root):
        if x.tag == "a" and x.attrs.get("href"):
            target = canonical(url, x.attrs["href"])
            if target and target != url:
                result.add(target)
    return sorted(result)


def index_cards(root, url):
    """Счётчик читаем из актуальной ссылки каталога, не из имени группы."""
    result = {}
    for node in walk(root):
        if node.tag != "a" or not node.attrs.get("href"):
            continue
        link = canonical(url, node.attrs["href"])
        if not link or not urlsplit(link).path.startswith("/docs/catalog/"):
            continue
        match = re.search(r"(?<![0-9])([0-9]+)\s*endpoints?\b", clean(raw_text(node)), re.I)
        if match:
            count = int(match[1])
            if link in result and result[link] != count:
                raise ValueError("conflicting catalog card counts")
            result[link] = count
    return result


def tab_gaps(root):
    # Отсутствие панели в HTML означает, что SSR не включил часть примеров.
    # Не выдаём активную вкладку за полный набор response variants.
    nodes = list(walk(root))
    ids = {x.attrs.get("id") for x in nodes if x.attrs.get("id")}
    return [{"title": clean(raw_text(x)), "panel": x.attrs.get("aria-controls", "")}
            for x in nodes if x.attrs.get("role") == "tab" and x.attrs.get("aria-controls") not in ids]


def no_duplicate(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate key in example")
        result[key] = value
    return result


def reject_constant(value):
    raise ValueError("non-JSON constant: " + value)


def example_kind(text):
    value = text.strip()
    if value.startswith(("{", "[")):
        try:
            # Decimal сохраняет значение; сам исходный пример остаётся строкой.
            json.loads(value, parse_float=Decimal, parse_int=Decimal,
                       parse_constant=reject_constant, object_pairs_hook=no_duplicate)
            return "json"
        except (ValueError, ArithmeticError, RecursionError):
            return "json_like_unparsed"
    if value.startswith("<?xml") or "<sbe:messageSchema" in value:
        return "xml"
    if value.startswith("curl"):
        return "curl"
    return "other"


def text_blocks(items):
    return "\n".join(item.get("text", "") for item in items if item["kind"] in ("text", "heading"))


def evidence(items):
    headings, tables, examples, pagination, finance = [], [], [], [], []
    context = []
    for item in items:
        kind = item["kind"]
        if kind == "heading":
            context = [(n, v) for n, v in context if n < item["level"]]
            context.append((item["level"], item["text"]))
            headings.append(item["text"])
        elif kind == "table":
            tables.append({"section": [v for _, v in context], "rows": item["rows"]})
            for row in item["rows"]:
                candidate = {"section": [v for _, v in context], "row": row}
                joined = " ".join(row)
                if PAGE_WORDS.search(joined):
                    pagination.append(candidate)
                if FIN_WORDS.search(joined):
                    finance.append(candidate)
        elif kind == "example":
            examples.append({"section": [v for _, v in context], "format": example_kind(item["text"]), "raw": item["text"]})
        elif kind == "text":
            candidate = {"section": [v for _, v in context], "text": item["text"]}
            if PAGE_WORDS.search(item["text"]):
                pagination.append(candidate)
            if FIN_WORDS.search(item["text"]):
                finance.append(candidate)
    return {"headings": headings, "tables": tables, "examples": examples,
            "pagination_evidence": pagination, "financial_evidence": finance,
            "blocks": items}


def protocol_evidence(source, ev):
    path = urlsplit(source).path
    if "/websocket/" not in path and "/sbe/" not in path:
        return []
    results = []
    for example in ev["examples"]:
        raw = example["raw"].strip()
        if example["format"] == "json":
            value = json.loads(raw, parse_float=Decimal, parse_int=Decimal,
                               parse_constant=reject_constant, object_pairs_hook=no_duplicate)
            if not isinstance(value, dict):
                continue
            op = value.get("op")
            if op not in ("subscribe", "unsubscribe", "trade", "login"):
                continue
            candidates = []
            if isinstance(value.get("topic"), str):
                candidates.append({"topic": value["topic"], "category": value.get("category") if isinstance(value.get("category"), str) else None})
            if isinstance(value.get("args"), list):
                for arg in value["args"]:
                    if isinstance(arg, dict) and (isinstance(arg.get("topic"), str) or isinstance(arg.get("channel"), str)):
                        candidates.append({k: arg[k] for k in ("topic", "channel", "instType", "category") if isinstance(arg.get(k), str)})
            for channel in candidates:
                # Каналы обнаружены в примере запроса, не активированы.
                results.append({"kind": "ws_request_candidate", "source": source, "op": op,
                                "channel": channel, "state": "EXTRACTED_NOT_REVIEWED"})
        elif example["format"] == "xml" and "<sbe:messageSchema" in raw:
            if "<!DOCTYPE" in raw.upper() or "<!ENTITY" in raw.upper():
                continue
            try:
                schema = ET.fromstring(raw)
            except ET.ParseError:
                continue
            results.append({"kind": "sbe_schema_candidate", "source": source,
                            "schema_id": schema.get("id"), "version": schema.get("version"),
                            "byte_order": schema.get("byteOrder"),
                            "templates": [{"name": x.get("name"), "id": x.get("id")} for x in schema if x.tag.rsplit("}", 1)[-1] == "message"],
                            "state": "EXTRACTED_NOT_REVIEWED"})
    return results


def operation(profile, source, title, header, items):
    # Единственная пара method/path в заголовке. При противоречии не угадываем.
    pairs = set(ENDPOINT.findall(text_blocks(header)))
    for item in header:
        if item["kind"] == "example":
            # Legacy HTTP Request иногда оформлен отдельным <pre>.
            # Не принимаем curl, JSON или строку с произвольным префиксом.
            value = item["text"].strip()
            if re.fullmatch(r"(?:" + METHOD + r")\s+/api/[A-Za-z0-9_./{}-]+", value):
                pairs.update(ENDPOINT.findall(value))
    if len(pairs) != 1:
        return None
    method, path = next(iter(pairs))
    text = text_blocks(items)
    info = evidence(items)
    return {"profile": profile, "method": method, "path": path, "title": title,
            "source": source, "state": "EXTRACTED_NOT_REVIEWED", "executable": False,
            "rate_limit_evidence": list(dict.fromkeys(RATE.findall(text))),
            "permission_evidence": list(dict.fromkeys(PERMISSION.findall(text))), **info}


def rest_operations(items, source, profile):
    """Два наблюдённых формата: legacy HTTP Request и modern h2 + method/path.
    Не обнаруженная структура считается пробелом, не endpoint с пустой схемой.
    """
    legacy = "/legacy-docs/" in urlsplit(source).path
    if legacy:
        for index, item in enumerate(items):
            if item["kind"] == "heading" and clean(item["text"]).casefold().rstrip("¶").strip() == "http request":
                end = next((i for i in range(index + 1, len(items)) if items[i]["kind"] == "heading"), len(items))
                title = next((x["text"] for x in items if x["kind"] == "heading" and x["level"] == 1), "")
                record = operation(profile, source, title, items[index+1:end], items)
                return [record] if record else []
        return []
    result = []
    # На актуальной странице раздела один h2 соответствует одной операции;
    # h3 Request/Response Parameters и их подзаголовки остаются внутри блока.
    indices = [i for i, x in enumerate(items) if x["kind"] == "heading" and x["level"] == 2]
    for i, start in enumerate(indices):
        stop = indices[i+1] if i+1 < len(indices) else len(items)
        section = items[start:stop]
        header_end = next((j for j in range(1, len(section)) if section[j]["kind"] == "heading"), len(section))
        record = operation(profile, source, section[0]["text"], section[1:header_end], section)
        if record:
            result.append(record)
    # Некоторые группы содержат единственную операцию в h1.
    if not result:
        start = next((i for i, x in enumerate(items) if x["kind"] == "heading" and x["level"] == 1), None)
        if start is not None:
            section = items[start:]
            end = next((j for j in range(1, len(section)) if section[j]["kind"] == "heading"), len(section))
            record = operation(profile, source, section[0]["text"], section[1:end], section)
            if record:
                result.append(record)
    return result


class OfficialRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        allowed = canonical(req.full_url, newurl)
        if not allowed:
            raise ValueError("redirect outside documentation allowlist")
        return super().redirect_request(req, fp, code, msg, headers, allowed)


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    # Замена целого файла, не частично записанный JSON при Ctrl+C.
    temp = path.with_suffix(path.suffix + ".tmp")
    temp.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    temp.replace(path)


class Fetcher:
    def __init__(self, output, args):
        self.output = output
        self.args = args
        self.last = 0.0
        self.opener = build_opener(OfficialRedirect())
        self.robots = None
        self.chrome = next((p for name in ("google-chrome", "google-chrome-stable", "chromium", "chromium-browser") if (p := shutil.which(name))), None)
        self.cache = output / "pages"
        self.cache.mkdir(parents=True, exist_ok=True)

    def pause(self):
        time.sleep(max(0.0, self.args.delay - (time.monotonic() - self.last)))
        self.last = time.monotonic()

    def check_robots(self, url):
        if self.robots is None:
            self.pause()
            rp = RobotFileParser()
            try:
                with self.opener.open(Request("https://www.bitget.com/robots.txt", headers={"User-Agent": UA}), timeout=self.args.timeout) as response:
                    body = response.read(1024 * 1024 + 1)
                    if len(body) > 1024 * 1024:
                        raise ValueError("robots.txt exceeds limit")
                rp.parse(body.decode("utf-8", errors="replace").splitlines())
            except HTTPError as error:
                if error.code not in (404, 410):
                    raise
                rp.parse([])
            self.robots = rp
        if not self.robots.can_fetch(UA, url):
            raise ValueError("robots.txt denies collection")

    @staticmethod
    def key(url):
        # Обратимое имя без смешения путей (не контрольная сумма исходников).
        from base64 import urlsafe_b64encode
        return urlsafe_b64encode(url.encode()).decode().rstrip("=")

    def get(self, url, render=False):
        if canonical(url, url) != url:
            raise ValueError("invalid source URL")
        path = self.cache / (self.key(url) + (".rendered.json" if render else ".json"))
        if path.exists() and (self.args.offline or not self.args.refresh):
            return json.loads(path.read_text(encoding="utf-8"))
        if self.args.offline:
            raise ValueError("not in local evidence cache")
        self.check_robots(url)
        self.pause()
        if render:
            if not self.chrome:
                raise ValueError("Chrome/Chromium not installed")
            # Только новый временный профиль: не читаем личные cookies/ключи.
            # Не отключаем браузерный sandbox. Браузер может загружать ресурсы
            # страницы, но не открывает пользовательскую торговую сессию.
            with tempfile.TemporaryDirectory(prefix="qxs-bitget-doc-") as profile:
                # Ограничиваем stdout файлом и RLIMIT_FSIZE вместо накопления
                # произвольного вывода браузера в RAM.
                import resource
                def limit_file():
                    resource.setrlimit(resource.RLIMIT_FSIZE, (MAX_BYTES, MAX_BYTES))
                with tempfile.TemporaryFile() as output:
                    completed = subprocess.run([self.chrome, "--headless", "--disable-gpu", "--no-first-run",
                        "--no-default-browser-check", f"--user-data-dir={profile}", "--dump-dom",
                        "--virtual-time-budget=5000", url], stdout=output, stderr=subprocess.DEVNULL,
                        timeout=max(30, self.args.timeout), check=False, preexec_fn=limit_file)
                    if completed.returncode != 0:
                        raise ValueError(f"browser render failed ({completed.returncode})")
                    output.seek(0)
                    raw = output.read(MAX_BYTES + 1)
            final = url  # dump-dom не сообщает redirect; не используем как подтверждение origin API.
        else:
            with self.opener.open(Request(url, headers={"User-Agent": UA, "Accept": "text/html", "Accept-Encoding": "identity"}), timeout=self.args.timeout) as response:
                final = canonical(url, response.geturl())
                if not final:
                    raise ValueError("unexpected final URL")
                if response.headers.get_content_type() not in ("text/html", "application/xhtml+xml"):
                    raise ValueError("not HTML")
                raw = response.read(MAX_BYTES + 1)
        if len(raw) > MAX_BYTES or not raw:
            raise ValueError("document size limit or empty document")
        html = raw.decode("utf-8", errors="strict")
        result = {"requested_url": url, "final_url": final, "retrieved_at": utc_now(),
                  "mode": "browser" if render else "http", "html": html}
        write_json(path, result)
        return result


def group_match(url, group):
    return url == group or url.startswith(group + "/")


def run(args):
    sources = json.loads(args.sources.read_text(encoding="utf-8"))
    groups = {g["source"]: (p["profile"], g["name"], g["advertised_count"]) for p in sources["rest"] for g in p["groups"]}
    roots = [p["source"] for p in sources["rest"]]
    legacy_roots = sources["legacy_roots"]
    explicit = sources["extra_pages"]
    todo = deque(dict.fromkeys(roots + list(groups) + legacy_roots + explicit))
    seen = set()
    pages = []
    records = defaultdict(list)
    group_keys = defaultdict(set)
    errors = []
    live_indexes = {}
    protocols = []
    output = args.output
    output.mkdir(parents=True, exist_ok=True)
    fetcher = Fetcher(output, args)
    consecutive_failures = 0
    while todo and len(seen) < args.max_pages:
        url = todo.popleft()
        if url in seen:
            continue
        seen.add(url)
        group = next((g for g in groups if group_match(url, g)), None)
        profile = groups[group][0] if group else ("classic-v2" if "/classic/" in url else "uta-v3")
        try:
            doc = fetcher.get(url)
            dom = tree(doc["html"])
            items = list(blocks(article(dom)))
            links = page_links(dom, doc["final_url"])
            operations = rest_operations(items, url, profile)
            # Групповые страницы могут отдавать только shell SPA. При наличии
            # браузера пытаемся получить DOM; иначе фиксируем пропуск.
            needs_render = (group and not operations and not any(group_match(link, group) for link in links)) or (url in roots and not index_cards(dom, url))
            if needs_render and args.render and (fetcher.chrome or args.offline):
                doc = fetcher.get(url, render=True)
                dom = tree(doc["html"])
                items = list(blocks(article(dom)))
                links = page_links(dom, url)
                operations = rest_operations(items, url, profile)
            if url in roots:
                live_indexes[url] = index_cards(dom, url)
            for op in operations:
                key = (op["profile"], op["method"], op["path"])
                records[key].append(op)
                if group:
                    group_keys[group].add(key)
            ev = evidence(items)
            protocols.extend(protocol_evidence(url, ev))
            # Данные всего документа важны для WS login/ACK/push, SBE XML,
            # OAuth, rate-limit, changelog и общей документации ошибок.
            page = {"source": url, "final_url": doc["final_url"], "retrieved_at": doc["retrieved_at"],
                    "mode": doc["mode"], "operation_count": len(operations), "links": links,
                    "evidence": ev, "unrendered_tab_panels": tab_gaps(article(dom)), "state": "EXTRACTED_NOT_REVIEWED"}
            pages.append(page)
            # Переходим только по подтверждённым ссылкам: все legacy-разделы,
            # страницы текущей группы, WS/Agent Hub. Никаких guessed endpoints.
            for link in links:
                path = urlsplit(link).path
                allowed = path.startswith(("/legacy-docs/uta/", "/legacy-docs/classic/"))
                allowed = allowed or any(group_match(link, g) for g in groups)
                allowed = allowed or path.startswith(("/docs/uta/websocket/", "/docs/classic/websocket/"))
                if allowed and link not in seen:
                    todo.append(link)
            consecutive_failures = 0
            print(f"[{len(seen)}] {len(operations)} REST: {url}", flush=True)
        except (OSError, ValueError, UnicodeError, subprocess.SubprocessError, RecursionError) as error:
            errors.append({"source": url, "error": str(error)})
            consecutive_failures += 1
            print(f"[{len(seen)}] ERROR {url}: {error}", file=sys.stderr, flush=True)
            # 429 не обходим повторными попытками или другим origin.
            if isinstance(error, HTTPError) and error.code == 429:
                break
            if consecutive_failures >= 8 and not args.offline:
                break
    index_differences = []
    for p in sources["rest"]:
        expected = {g["source"]: g["advertised_count"] for g in p["groups"]}
        observed = live_indexes.get(p["source"], {})
        if expected != observed:
            index_differences.append({"profile": p["profile"], "expected": expected, "observed": observed})
    audit = []
    for url, (profile, name, advertised) in groups.items():
        keys = sorted(group_keys[url])
        audit.append({"profile": profile, "group": name, "source": url, "advertised": advertised,
                      "extracted_unique": len(keys), "difference": len(keys) - advertised,
                      "count_matches": len(keys) == advertised, "keys": [list(k) for k in keys]})
    operations = [{"profile": key[0], "method": key[1], "path": key[2], "state": "EXTRACTED_NOT_REVIEWED",
                   "executable": False, "sources": values} for key, values in sorted(records.items())]
    sdk_path = args.sources.with_name("sdk-uta-index.tsv")
    with sdk_path.open(encoding="utf-8", newline="") as handle:
        sdk = list(csv.DictReader(handle, delimiter="\t"))
    sdk_keys = {( "uta-v3", row["method"], row["path"]) for row in sdk}
    if len(sdk_keys) != len(sdk):
        raise ValueError("duplicate SDK candidate")
    sdk_comparison = {"source": "https://github.com/Bitget-AI/agent-sdk/blob/63923fff36d11f7b82558c4532d0395c5b0e820a/openapi.yaml",
                      "sdk_candidates": len(sdk), "sdk_only": [list(x) for x in sorted(sdk_keys - records.keys())],
                      "documentation_only": [list(x) for x in sorted(k for k in records if k[0] == "uta-v3" and k not in sdk_keys)],
                      "matched": len(sdk_keys & records.keys())}
    # Не объявляем полное исследование даже если количество совпало. Нужна
    # endpoint-level сверка типов/required, вариантов, семантики и ограничений.
    summary = {"created_at": utc_now(), "advertised_rest": sum(x[2] for x in groups.values()),
               "groups_expected": len(groups), "groups_count_matches": sum(x["count_matches"] for x in audit),
               "pages_attempted": len(seen), "pages_extracted": len(pages),
               "unique_rest_candidates": len(operations), "unreviewed_candidates": len(operations),
               "group_count_mismatches": [x for x in audit if not x["count_matches"]],
               "live_index_differences": index_differences,
               "documents_with_unrendered_tabs": [p["source"] for p in pages if p["unrendered_tab_panels"]],
               "errors": errors, "unvisited_discovered_urls": sorted(set(todo) - seen),
               "reviewed_contracts": 0, "executable_operations": 0,
               "full_endpoint_review_complete": False, "live_mcp_tools_list_verified": False}
    write_json(output / "groups.json", audit)
    write_json(output / "sdk-comparison.json", sdk_comparison)
    write_json(output / "protocol-candidates.json", protocols)
    write_json(output / "operations.json", operations)
    write_json(output / "documents.json", pages)
    write_json(output / "summary.json", summary)
    print(json.dumps({k: v for k, v in summary.items() if not isinstance(v, list)}, indent=2), flush=True)
    print(f"Evidence: {output}", flush=True)
    return 2 if errors or index_differences or summary["unvisited_discovered_urls"] or summary["documents_with_unrendered_tabs"] or any(not x["count_matches"] for x in audit) else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sources", type=Path, default=ROOT / "exchanges/bitget/research/sources.json")
    parser.add_argument("--output", type=Path, default=ROOT / "build/bitget-research")
    parser.add_argument("--offline", action="store_true", help="analyse existing page cache only")
    parser.add_argument("--refresh", action="store_true", help="retrieve again instead of using cache")
    parser.add_argument("--render", action="store_true", help="render empty catalog group pages with isolated Chrome")
    parser.add_argument("--delay", type=float, default=1.0)
    parser.add_argument("--timeout", type=int, default=25)
    parser.add_argument("--max-pages", type=int, default=1800)
    args = parser.parse_args()
    if not 0.5 <= args.delay <= 60 or not 1 <= args.timeout <= 120 or not 1 <= args.max_pages <= 5000 or (args.refresh and args.offline):
        parser.error("invalid collection limits or conflicting mode")
    return run(args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("Collection interrupted; completed page cache retained.", file=sys.stderr)
        sys.exit(130)
    except (OSError, ValueError, KeyError) as error:
        print(f"Research failed: {error}", file=sys.stderr)
        sys.exit(1)
