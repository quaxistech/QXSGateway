#!/usr/bin/env python3
"""Воспроизводимый импорт контрактов из уже сохранённой документации Bitget.

Читает данные Zudoku как JSON, не выполняет JavaScript, curl, API-вызовы
или код из примеров. Импортированные контракты НЕ являются разрешением
на исполнение. Все схемы и описания производителя остаются отдельно
от runtime manifest.json. Запуск без --supplement полностью офлайн.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import sys
import tempfile
from urllib.parse import urljoin, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener
from urllib.error import URLError
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]
MAX_ENTRY = 24 * 1024 * 1024
MAX_TOTAL = 512 * 1024 * 1024
MAX_MEMBERS = 10000
MAX_DEPTH = 128
METHODS = {"get", "post", "put", "patch", "delete", "head", "options"}
MARKER = re.compile(r"^\s*window\.ZUDOKU_DATA\s*=\s*")
JS_REDIRECT = re.compile(r'window\.location\.href\s*=\s*"(/docs/catalog/[A-Za-z0-9_/-]+)"\s*;')
GROUP = re.compile(r"/docs/catalog/([a-z0-9-]+)(?:/[^?#]*)?\Z")
PATH = re.compile(r"/api/[A-Za-z0-9_./{}-]+\Z")
IDENT = re.compile(r"[A-Za-z0-9_.-]{1,128}\Z")
RATE = re.compile(r"(?im)^\s*(?:[-*]\s*)?(?:rate|frequency)\s+limit\s*[:：]\s*(.+)$")
PERMISSION = re.compile(r"(?im)^\s*(?:[-*]\s*)?permission\s*[:：]\s*(.+)$")
PAGING = re.compile(r"(?i)\b(cursor|idLessThan|idGreaterThan|pageSize|pageNo|pageNum|pageIndex|limit|startTime|endTime|pagination|nextPage|hasNext|endId|lastId|nextCursor|nextId|offset)\b")
FINANCE = re.compile(r"(?i)(price|qty|quantity|amount|size|precision|multiplier|leverage|notional|minimum|maximum|tick|step|scale|fee|margin|rate|slippage|decimal|rounding|\bmin\b|\bmax\b)")


@dataclass(frozen=True, slots=True)
class Number:
    # Не float и не string в JSON. Сохраняет точную исходную лексему,
    # включая знак нуля, экспоненту и конечные нули дробной части.
    raw: str


def unique(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError(f"duplicate JSON key: {key!r}")
        out[key] = value
    return out


def reject_constant(value):
    raise ValueError(f"non-JSON constant: {value}")


DECODER = json.JSONDecoder(parse_int=Number, parse_float=Number,
                           parse_constant=reject_constant, object_pairs_hook=unique)


def loads(text):
    return json.loads(text, parse_int=Number, parse_float=Number,
                      parse_constant=reject_constant, object_pairs_hook=unique)


def encode(value, depth=0):
    """Сериализация обычного JSON с точными исходными числами, без float."""
    if depth > MAX_DEPTH:
        raise ValueError("JSON depth limit")
    if isinstance(value, Number):
        if not re.fullmatch(r"-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?", value.raw):
            raise ValueError("invalid number token")
        return value.raw
    if value is None or isinstance(value, (str, bool, int)):
        return json.dumps(value, ensure_ascii=False, allow_nan=False)
    if isinstance(value, list):
        return "[" + ",".join(encode(x, depth + 1) for x in value) + "]"
    if isinstance(value, dict):
        return "{" + ",".join(json.dumps(k, ensure_ascii=False) + ":" + encode(v, depth + 1)
                              for k, v in sorted(value.items())) + "}"
    raise ValueError(f"unsupported JSON type: {type(value).__name__}")


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    # Каждая запись — самостоятельный JSON-документ. Отдельная временная
    # запись исключает частично записанный файл при ошибке ввода-вывода.
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                     prefix=".import-", delete=False) as out:
        tmp = Path(out.name)
        try:
            out.write(encode(value) + "\n")
        except BaseException:
            tmp.unlink(missing_ok=True)
            raise
    try:
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def official_url(url, catalog=False):
    p = urlsplit(url)
    if p.scheme != "https" or p.netloc != "www.bitget.com" or p.query or p.fragment:
        return False
    if any(x in (".", "..") for x in p.path.split("/")) or "%" in p.path or "\\" in p.path:
        return False
    return bool(GROUP.fullmatch(p.path)) if catalog else p.path.startswith(("/docs/", "/legacy-docs/", "/support/articles/"))


def group_of(url):
    if not official_url(url, catalog=True):
        return None
    return GROUP.fullmatch(urlsplit(url).path)[1]


def source_url(base, path):
    url = urljoin(base, path.split("#", 1)[0])
    if not official_url(url, catalog=True) or group_of(url) != group_of(base):
        raise ValueError("external or cross-group documentation link")
    return url


class Scripts(HTMLParser):
    """Извлекаем только содержимое script; остальной HTML не исполняется."""
    def __init__(self):
        super().__init__(convert_charrefs=False)
        self.inside = False
        self.items = []
        self.parts = []

    def handle_starttag(self, tag, attrs):
        if tag == "script":
            self.inside = True
            self.parts = []

    def handle_data(self, data):
        if self.inside:
            self.parts.append(data)

    def handle_endtag(self, tag):
        if tag == "script" and self.inside:
            value = "".join(self.parts)
            if MARKER.match(value):
                self.items.append(value)
            self.inside = False
            self.parts = []


def embedded(html):
    # Быстро пропускаем сотни legacy-страниц, где этого формата нет.
    if "window.ZUDOKU_DATA" not in html:
        return None
    parser = Scripts()
    parser.feed(html)
    parser.close()
    if not parser.items:
        return None
    if len(parser.items) != 1:
        raise ValueError("ambiguous ZUDOKU_DATA")
    s = parser.items[0]
    result, end = DECODER.raw_decode(s, MARKER.match(s).end())
    if s[end:].strip() not in ("", ";") or not isinstance(result, dict):
        raise ValueError("invalid ZUDOKU_DATA suffix")
    if not isinstance(result.get("queries"), list):
        raise ValueError("missing Zudoku queries")
    return result


def navigation_links(items, base):
    result = set()
    for item in items:
        if not isinstance(item, dict):
            continue
        for candidate in (item.get("to"), (item.get("link") or {}).get("path")):
            if isinstance(candidate, str):
                try:
                    result.add(source_url(base, candidate))
                except ValueError:
                    pass  # Не следуем за другими разделами/доменами.
        result.update(navigation_links(item.get("items") or [], base))
    return result


class Corpus:
    def __init__(self, groups):
        self.groups = {group_of(x["source"]): x for x in groups}
        if len(self.groups) != len(groups):
            raise ValueError("duplicate group")
        self.nav = defaultdict(dict)
        self.contracts = defaultdict(dict)
        self.links = defaultdict(set)
        self.conflicts = []
        self.redirects = {}
        self.pages = set()
        self.errors = []

    def ingest(self, page):
        url = page["final_url"]
        requested = page["requested_url"]
        name = group_of(url)
        if name not in self.groups:
            return
        if group_of(requested) != name:
            raise ValueError("unexpected group redirect")
        html = page["html"]
        data = embedded(html)
        if data is None:
            match = JS_REDIRECT.search(html)
            if match:
                self.redirects[name] = source_url(url, match[1])
            return
        self.pages.add(url)
        for query in data["queries"]:
            key = query.get("queryKey")
            if not isinstance(key, list) or not key or not isinstance(key[0], str):
                continue
            payload = (query.get("state") or {}).get("data")
            if key[0] == "plugin-navigation" and isinstance(payload, list):
                self.links[name].update(navigation_links(payload, url))
            if not isinstance(payload, dict) or not isinstance(payload.get("schema"), dict):
                continue
            schema = payload["schema"]
            if key[0].startswith("query GetNavigationOperations("):
                for tag in schema.get("tags") or []:
                    for entry in tag.get("operations") or []:
                        self.put_nav(name, entry, tag["slug"], url)
            if key[0].startswith("query OperationsForTag("):
                tag = schema.get("tag") or {}
                for op in tag.get("operations") or []:
                    self.put_contract(name, op, tag["name"], url, page.get("retrieved_at"))

    @staticmethod
    def identity(op):
        oid, method, path = op["operationId"], op["method"], op["path"]
        if not isinstance(oid, str) or not IDENT.fullmatch(oid) or method not in METHODS:
            raise ValueError("invalid operation identity")
        if not isinstance(path, str) or not PATH.fullmatch(path) or any(x in (".", "..", "") for x in path[1:].split("/")):
            raise ValueError("invalid endpoint path")
        return oid, method, path

    def put_nav(self, name, entry, tag, url):
        oid, method, path = self.identity(entry)
        value = {"method": method, "path": path, "tag": tag, "slug": entry["slug"]}
        previous = self.nav[name].get(oid)
        if previous is not None and previous != value:
            self.conflicts.append({"group": name, "id": oid, "source": url, "kind": "navigation_conflict", "old": previous, "new": value})
        else:
            self.nav[name][oid] = value

    def put_contract(self, name, op, tag, url, date):
        oid, method, path = self.identity(op)
        if not isinstance(op.get("responses"), list) or not isinstance(op.get("parameters"), list):
            raise ValueError("missing operation payload")
        # Не исполняем и не предполагаем доверие к servers из документа.
        record = {"group": name, "profile": self.groups[name]["profile"], "tag": tag,
                  "id": oid, "method": method.upper(), "path": path,
                  "source_urls": [url], "retrieved_at": date, "source_operation": op}
        previous = self.contracts[name].get(oid)
        if previous is None:
            self.contracts[name][oid] = record
        elif previous["source_operation"] != op or previous["tag"] != tag:
            # Даже при одинаковом ID разные версии не объединяем молча.
            self.conflicts.append({"group": name, "id": oid, "source": url, "kind": "operation_conflict", "record": record})
        elif url not in previous["source_urls"]:
            previous["source_urls"].append(url)

    def missing(self, name):
        return sorted(set(self.nav[name]) - set(self.contracts[name]))

    def extra(self, name):
        return sorted(set(self.contracts[name]) - set(self.nav[name]))


class SafeRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not official_url(newurl, catalog=True) or group_of(newurl) != group_of(req.full_url):
            raise ValueError("documentation redirect denied")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def supplement(corpus):
    """Только отсутствующие группы/теги; браузер не нужен, никаких API calls."""
    from datetime import datetime, timezone
    opener = build_opener(SafeRedirect())
    for name in sorted(corpus.groups):
        if corpus.contracts[name] and not corpus.missing(name) and not corpus.extra(name):
            continue
        base = corpus.groups[name]["source"]
        todo = [corpus.redirects.get(name, base)]
        seen = set()
        while todo:
            url = todo.pop(0)
            if url in seen:
                continue
            if corpus.nav[name] and not corpus.missing(name) and not corpus.extra(name):
                break
            if len(seen) >= 128:
                corpus.errors.append({"source": url, "error": "group fetch limit"})
                break
            seen.add(url)
            try:
                if not official_url(url, catalog=True) or group_of(url) != name:
                    raise ValueError("unexpected documentation URL")
                with opener.open(Request(url, headers={"User-Agent": "QXSGateway-Documentation-Research/2.0", "Accept": "text/html"}), timeout=30) as reply:
                    raw = reply.read(MAX_ENTRY + 1)
                    if len(raw) > MAX_ENTRY:
                        raise ValueError("HTML size limit")
                    final = reply.geturl()
                page = {"requested_url": url, "final_url": final, "html": raw.decode("utf-8"),
                        "retrieved_at": datetime.now(timezone.utc).isoformat(timespec="seconds")}
                corpus.ingest(page)
                todo.extend(sorted((corpus.links[name] | ({corpus.redirects[name]} if name in corpus.redirects else set())) - seen))
            except (OSError, ValueError, URLError) as exc:
                corpus.errors.append({"source": url, "error": str(exc)})
            print(f"{name}: {len(corpus.contracts[name])}/{len(corpus.nav[name])} structured contracts", flush=True)


ANNOTATIONS = {"description", "title", "examples", "example", "default", "$comment", "deprecated", "readOnly", "writeOnly"}
SIMPLE = {"type", "required", "const", "enum", "minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum",
          "minLength", "maxLength", "minItems", "maxItems", "minProperties", "maxProperties"}
BRANCHES = {"allOf", "anyOf", "oneOf", "prefixItems"}
NODES = {"items", "additionalProperties", "not"}


def project(schema, flags, path):
    """Только поддерживаемая структурная проекция. Не превращаем текст
    в придуманные bounds/enum/required. Неизвестный assertion — отказ.
    """
    if isinstance(schema, bool):
        return schema
    if not isinstance(schema, dict):
        flags.add(f"missing_schema:{path}")
        return None
    out = {}
    for key, val in schema.items():
        loc = f"{path}/{key}"
        if key in ANNOTATIONS:
            continue
        if key in {"format", "discriminator", "x-support-matrix"}:
            # Сохраняются в source_operation. Требуют отдельной проверки;
            # не объявляем структурную проекцию полной бизнес-схемой.
            flags.add(f"semantic_annotation:{loc}")
            continue
        if key == "nullable":
            if val is not True and val is not False:
                flags.add(f"unsupported_nullable:{path}")
                return None
            continue
        if key in SIMPLE:
            out[key] = val
        elif key == "properties":
            if not isinstance(val, dict):
                return None
            out[key] = {}
            for k, v in val.items():
                child = project(v, flags, loc + "/" + k.replace("~", "~0").replace("/", "~1"))
                if child is None:
                    return None
                out[key][k] = child
        elif key in NODES:
            child = project(val, flags, loc)
            if child is None:
                return None
            out[key] = child
        elif key in BRANCHES:
            if not isinstance(val, list) or not val:
                return None
            out[key] = []
            for i, v in enumerate(val):
                child = project(v, flags, f"{loc}/{i}")
                if child is None:
                    return None
                out[key].append(child)
        else:
            flags.add(f"unsupported_keyword:{loc}")
            return None
    if schema.get("nullable") is True:
        t = out.get("type")
        if isinstance(t, str):
            out["type"] = t if t == "null" else [t, "null"]
        elif isinstance(t, list):
            if "null" not in t:
                out["type"] = t + ["null"]
        elif t is None:
            # OAS nullable без явного type не задаёт тип. Это не доказательство
            # что data обязательно null. Сохраняем неопределённость.
            flags.add(f"nullable_without_type:{path}")
        else:
            flags.add(f"unsupported_nullable:{path}")
            return None
    if not out:
        flags.add(f"unconstrained_schema:{path}")
    return out


def schema_fields(schema, location, path, flags, pagination, finance, field_name=None):
    if not isinstance(schema, dict):
        return
    desc = schema.get("description")
    last = field_name if field_name is not None else path.rsplit("/", 1)[-1]
    text = desc if isinstance(desc, str) else ""
    # Индекс доказательств, не выдуманный алгоритм pagination/precision.
    if PAGING.search(last) or PAGING.search(text):
        pagination.append({"location": location, "pointer": path, "field": last, "description": text})
    if FINANCE.search(last) or FINANCE.search(text):
        finance.append({"location": location, "pointer": path, "field": last, "description": text})
    for key, value in (schema.get("properties") or {}).items():
        schema_fields(value, location, path + "/properties/" + key.replace("~", "~0").replace("/", "~1"), flags, pagination, finance)
    if isinstance(schema.get("items"), dict):
        schema_fields(schema["items"], location, path + "/items", flags, pagination, finance)
    for k in BRANCHES:
        for i, v in enumerate(schema.get(k) or []):
            schema_fields(v, location, f"{path}/{k}/{i}", flags, pagination, finance)


def cases_for(record):
    op = record["source_operation"]
    flags = {"auth_and_effect_review_required", "cross_field_and_prose_rules_review_required", "no_execution"}
    if op.get("security") is None:
        flags.add("security_unspecified_in_source")
    desc = op.get("description") or ""
    rates, permissions = RATE.findall(desc), PERMISSION.findall(desc)
    if not rates:
        flags.add("no_explicit_rate_line")
    if not permissions:
        flags.add("no_explicit_permission_line")
    if op.get("deprecated") is True:
        flags.add("deprecated_source")
    if not op.get("responses") or all(x.get("statusCode") == "200" for x in op["responses"]):
        flags.add("endpoint_error_variants_not_structured")
    pagination, finance, cases = [], [], []
    if PAGING.search(desc):
        pagination.append({"location": "operation", "pointer": "/description", "description": desc})
    if FINANCE.search(desc):
        finance.append({"location": "operation", "pointer": "/description", "description": desc})
    for i, p in enumerate(op["parameters"]):
        path = f"/parameters/{i}"
        if p.get("in") != "query":
            flags.add(f"unsupported_parameter_location:{path}")
        field = {"description": p.get("description") or "", **(p.get("schema") or {})}
        schema_fields(field, "request", path + "/schema", flags, pagination, finance, p.get("name"))
    if op["parameters"]:
        fields = {}
        required = []
        failed = False
        for i, p in enumerate(op["parameters"]):
            name = p.get("name")
            if not isinstance(name, str) or name in fields or p.get("in") != "query":
                flags.add("ambiguous_query_fields")
                failed = True
                break
            projected = project(p.get("schema"), flags, f"/parameters/{i}/schema")
            if projected is None:
                failed = True
                break
            fields[name] = projected
            if p.get("required") is True:
                required.append(name)
            elif p.get("required") is not False:
                flags.add(f"parameter_required_unspecified:{i}")
        if not failed:
            cases.append({"name": "query", "location": "query", "schema": {"type": "object", "properties": fields, "required": required}, "examples": []})
    body = op.get("requestBody") or {}
    for i, content in enumerate(body.get("content") or []):
        path = f"/requestBody/content/{i}/schema"
        src = content.get("schema")
        schema_fields(src, "request", path, flags, pagination, finance)
        projected = project(src, flags, path)
        if body.get("required") is None:
            flags.add("body_required_unspecified")
        if projected is not None:
            cases.append({"name": f"body-{i}", "location": "body", "media_type": content.get("mediaType"), "schema": projected,
                          "examples": collect_examples(content, src)})
    if not op["parameters"] and not body.get("content"):
        # Пустая карта параметров Gateway, а не утверждение о парсере биржи.
        cases.append({"name": "no-parameters", "location": "query", "schema": {"type": "object", "properties": {}, "additionalProperties": False},
                      "examples": [{"name": "gateway-empty-parameters", "value": {}}]})
    for i, response in enumerate(op["responses"]):
        for j, content in enumerate(response.get("content") or []):
            path = f"/responses/{i}/content/{j}/schema"
            src = content.get("schema")
            schema_fields(src, "response", path, flags, pagination, finance)
            projected = project(src, flags, path)
            if projected is not None:
                examples = collect_examples(content, src)
                if not examples:
                    flags.add(f"no_response_example:{i}/{j}")
                cases.append({"name": f"response-{i}-{j}", "location": "response", "status_code": response.get("statusCode"),
                              "media_type": content.get("mediaType"), "schema": projected, "examples": examples})
    return {"rate_evidence": rates, "permission_evidence": permissions,
            "pagination_evidence": pagination, "financial_evidence": finance,
            "review_flags": sorted(flags), "structural_cases": cases}


def collect_examples(content, schema):
    out = []
    for ex in content.get("examples") or []:
        if isinstance(ex, dict) and "value" in ex:
            out.append({"name": ex.get("name"), "value": ex["value"]})
    if isinstance(schema, dict):
        for i, v in enumerate(schema.get("examples") or []):
            out.append({"name": f"schema-example-{i}", "value": v})
        if "example" in schema:
            out.append({"name": "schema-example", "value": schema["example"]})
    return out


def read_corpus(names, read, base):
    groups = json.loads(read(base + "groups.json"), object_pairs_hook=unique)
    summary = json.loads(read(base + "summary.json"), object_pairs_hook=unique)
    original_ops = loads(read(base + "operations.json"))
    documents = loads(read(base + "documents.json"))
    corpus = Corpus(groups)
    for name in sorted(names):
        if name.startswith(base + "pages/") and name.endswith(".json"):
            page = json.loads(read(name), object_pairs_hook=unique)
            try:
                corpus.ingest(page)
            except (KeyError, TypeError, ValueError) as exc:
                corpus.errors.append({"source": page.get("requested_url"), "error": str(exc)})
    return corpus, summary, original_ops, documents


def archive_files(path):
    # При повторном исследовании можно использовать прежний build output,
    # а не заново создавать/копировать ZIP. Не следуем symlink.
    if path.is_dir():
        root = path.resolve()
        pages = root / "pages"
        if pages.is_symlink() or not pages.is_dir():
            raise ValueError("invalid pages directory")
        files = [root / n for n in ("groups.json", "summary.json", "operations.json", "documents.json")]
        files += sorted(pages.glob("*.json"))
        if len(files) > MAX_MEMBERS or any(f.is_symlink() or not f.is_file() for f in files):
            raise ValueError("invalid input files")
        if sum(f.stat().st_size for f in files) > MAX_TOTAL:
            raise ValueError("directory resource limit")
        entries = {f.relative_to(root).as_posix(): f for f in files}
        def read(name):
            with entries[name].open("rb") as f:
                raw = f.read(MAX_ENTRY + 1)
            if len(raw) > MAX_ENTRY:
                raise ValueError("file size limit")
            return raw.decode("utf-8")
        return read_corpus(entries, read, "")
    with zipfile.ZipFile(path) as z:
        infos = z.infolist()
        if len(infos) > MAX_MEMBERS or sum(x.file_size for x in infos) > MAX_TOTAL:
            raise ValueError("ZIP resource limit")
        names = {x.filename for x in infos}
        if len(names) != len(infos):
            raise ValueError("duplicate ZIP entry")
        # Не распаковываем пользовательские имена на файловую систему.
        def read(name):
            info = z.getinfo(name)
            if info.file_size > MAX_ENTRY:
                raise ValueError("ZIP entry size limit")
            return z.read(info).decode("utf-8")
        return read_corpus(names, read, "bitget-research/")


def protocol_data(documents, output):
    records, xmls = [], []
    for doc in documents:
        url = doc["source"]
        if not official_url(url):
            continue
        path = urlsplit(url).path
        if not ("/websocket" in path or "/sbe/" in path or "agent-hub" in path or "oauth" in path or "mcp" in path or "error" in path):
            continue
        e = doc["evidence"]
        examples = []
        for ex in e.get("examples") or []:
            raw = ex["raw"]
            # Новый сайт добавляет UI-метку Code; сама лексема JSON остаётся
            # неизменной. Original_raw сохраняем, никогда не выполняем код.
            normalized = raw[4:] if raw.startswith("Code") else raw
            entry = {**ex, "payload": normalized}
            if normalized.lstrip().startswith(("{", "[")):
                try:
                    value = loads(normalized)
                    entry["parsed_json"] = value
                    entry["parsed_format"] = "json"
                except (ValueError, RecursionError):
                    entry["parsed_format"] = "json_like_invalid"
            if normalized.lstrip().startswith("<?xml") and "<sbe:messageSchema" in normalized:
                # XML только данные. Запрещены DTD и entity declarations.
                if "<!DOCTYPE" in normalized or "<!ENTITY" in normalized:
                    raise ValueError("unsafe SBE XML")
                root = ET.fromstring(normalized)
                if root.tag != "{http://fixprotocol.io/2016/sbe}messageSchema":
                    raise ValueError("unexpected SBE root")
                entry["parsed_format"] = "sbe_xml"
                attrs = dict(root.attrib)
                xmls.append({"source": url, "version": attrs.get("version"), "schema_id": attrs.get("id"),
                             "byte_order": attrs.get("byteOrder"), "raw": normalized})
            examples.append(entry)
        records.append({"source": url, "retrieved_at": doc.get("retrieved_at"), "mode": doc.get("mode"),
                        "legacy": path.startswith("/legacy-docs/"), "state": "SOURCE_EXTRACTED_NOT_REVIEWED",
                        "headings": e.get("headings"), "tables": e.get("tables"), "examples": examples,
                        "blocks": e.get("blocks"), "links": doc.get("links")})
    write_json(output / "protocols.json", records)
    current_xml = [x for x in xmls if "/docs/" in x["source"]]
    if len(current_xml) == 1:
        (output / "sbe-current.xml").write_text(current_xml[0]["raw"], encoding="utf-8")
    write_json(output / "sbe-sources.json", xmls)
    return {"protocol_documents": len(records), "ws_current_documents": sum("/docs/" in r["source"] and "/websocket" in r["source"] for r in records),
            "ws_legacy_documents": sum("/legacy-docs/" in r["source"] and "/websocket" in r["source"] for r in records),
            "ws_current_json_examples": sum(x.get("parsed_format") == "json" for r in records if "/docs/" in r["source"] and "/websocket" in r["source"] for x in r["examples"]),
            "sbe_xml_sources": [{k: v for k, v in x.items() if k != "raw"} for x in xmls], "live_mcp_tools_verified": False}


def export(corpus, summary, original_ops, documents, output):
    output.mkdir(parents=True, exist_ok=True)
    records, index, groups, keys = [], [], [], defaultdict(list)
    counts = Counter()
    legacy = {}
    for x in original_ops:
        key = (x["profile"], x["method"], x["path"])
        if key in legacy:
            raise ValueError("duplicate legacy index")
        legacy[key] = x
    for name, g in sorted(corpus.groups.items()):
        group_records = []
        for oid, record in sorted(corpus.contracts[name].items()):
            record = {**record, **cases_for(record), "state": "SOURCE_EXTRACTED_NOT_REVIEWED", "executable": False}
            key = (record["profile"], record["method"], record["path"])
            keys[key].append({"group": name, "id": oid})
            record["legacy_sources"] = [x["source"] for x in legacy.get(key, {}).get("sources", []) if "/legacy-docs/" in x["source"]]
            source_op = record["source_operation"]
            counts["contracts"] += 1
            counts[record["profile"]] += 1
            counts["structural_schemas"] += len(record["structural_cases"])
            counts["query_parameters"] += len(source_op["parameters"])
            counts["body_contracts"] += bool(source_op["requestBody"]["content"])
            counts["contracts_with_pagination_evidence"] += bool(record["pagination_evidence"])
            counts["contracts_with_financial_evidence"] += bool(record["financial_evidence"])
            counts["contracts_with_response_examples"] += any(c["location"] == "response" and c["examples"] for c in record["structural_cases"])
            counts["response_examples"] += sum(len(c["examples"]) for c in record["structural_cases"] if c["location"] == "response")
            counts["request_body_examples"] += sum(len(c["examples"]) for c in record["structural_cases"] if c["location"] == "body")
            counts["unspecified_security"] += source_op.get("security") is None
            counts["only_http_200"] += all(x.get("statusCode") == "200" for x in source_op["responses"])
            index.append({"group": name, "profile": record["profile"], "method": record["method"], "path": record["path"], "id": oid,
                          "sources": record["source_urls"], "state": record["state"], "executable": False})
            group_records.append(record)
        # Каждый shard соответствует официальной группе. Не загружается
        # runtime manifest: это исходный материал и набор схем для review.
        if group_records:
            filename = f"groups/{name}.json"
            write_json(output / filename, group_records)
            records.append({"group": name, "file": filename, "contracts": len(group_records)})
        groups.append({"group": name, "profile": g["profile"], "source": g["source"], "advertised": g["advertised"],
                       "navigation_count": len(corpus.nav[name]), "structured_count": len(group_records),
                       "difference_from_advertised": len(group_records) - g["advertised"],
                       "missing_operation_ids": corpus.missing(name), "extra_operation_ids": corpus.extra(name), "direct_source": corpus.redirects.get(name),
                       "state": "NOT_CAPTURED" if not group_records else ("INCOMPLETE" if corpus.missing(name) or corpus.extra(name) else "NAVIGATION_MATCHED")})
    current_keys = set(keys)
    # Сохраняем только source evidence старой документации; не повышаем её
    # до текущей версии. Для всех ключей сохраняются дополнительные варианты.
    legacy_records = []
    for key, x in sorted(legacy.items()):
        legacy_records.append({"profile": key[0], "method": key[1], "path": key[2], "current_structured_match": key in current_keys,
                               "sources": [s for s in x["sources"] if "/legacy-docs/" in s["source"]]})
    write_json(output / "legacy-evidence.json", legacy_records)
    write_json(output / "index.json", index)
    write_json(output / "groups.json", groups)
    write_json(output / "aliases.json", [{"profile": k[0], "method": k[1], "path": k[2], "records": v} for k, v in sorted(keys.items()) if len(v) > 1])
    write_json(output / "conflicts.json", corpus.conflicts)
    write_json(output / "manifest.json", {"schema_version": 1, "kind": "BITGET_SOURCE_CONTRACTS", "activated": False, "groups": records})
    protocol = protocol_data(documents, output)
    report = {"source_archive_created_at": summary.get("created_at"), "advertised_rest": summary.get("advertised_rest"),
              "structured_groups": len(records), "groups_total": len(groups), **counts,
              "unique_profile_method_path": len(current_keys), "unique_method_path": len({(k[1], k[2]) for k in keys}),
              "legacy_parser_candidates": len(legacy), "legacy_parser_unmatched": len(set(legacy) - current_keys),
              "structured_unmatched_by_legacy_parser": len(current_keys - set(legacy)), "union_candidate_keys": len(current_keys | set(legacy)),
              "alias_keys": sum(len(v) > 1 for v in keys.values()), "source_conflicts": len(corpus.conflicts),
              "missing_groups": [g["group"] for g in groups if g["state"] != "NAVIGATION_MATCHED"],
              "source_errors": corpus.errors, "original_collection_errors": summary.get("errors", []),
              "reviewed_business_contracts": 0, "executable_operations": 0,
              "full_endpoint_review_complete": False, **protocol}
    write_json(output / "report.json", report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "bitget-contracts")
    parser.add_argument("--supplement", action="store_true", help="Download only missing official catalog groups/tags")
    args = parser.parse_args()
    corpus, summary, original_ops, documents = archive_files(args.archive)
    if args.supplement:
        supplement(corpus)
    report = export(corpus, summary, original_ops, documents, args.output)
    print(encode(report))
    # Неполное исследование не равно ошибке извлечения. Отдельный status
    # показывает, что материал нельзя объявлять полным. --supplement обязан
    # завершиться ошибкой, если хотя бы одна группа всё ещё не покрыта.
    if args.supplement and (report["missing_groups"] or report["source_conflicts"] or report["source_errors"]):
        return 2
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError, RecursionError, zipfile.BadZipFile) as error:
        print(f"IMPORT FAILED: {error}", file=sys.stderr)
        sys.exit(1)
