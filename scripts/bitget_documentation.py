#!/usr/bin/env python3
"""Инвентаризация действующего Bitget UTA V3: источник, а не runtime.

Без сети: строит по сохранённому корпусу полный реестр проверки.
--refresh: независимо сверяет современную навигацию и Zudoku-контракты.
Никаких запросов к торговому API, авторизации, выполнения JS или curl.
"""
from __future__ import annotations

import argparse
from collections import defaultdict, deque
from datetime import datetime, timezone
from hashlib import sha256
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import sys
import time
from urllib.parse import urljoin, urlsplit
from urllib.request import build_opener, HTTPRedirectHandler, Request
from urllib.robotparser import RobotFileParser

ROOT = Path(__file__).resolve().parents[1]
HOST = 'www.bitget.com'
CATALOG = f'https://{HOST}/docs/uta/catalog'
GROUP = re.compile(r'/docs/catalog/([a-z0-9-]+)(?:/[A-Za-z0-9_-]+)*/?\Z')
CURRENT = re.compile(r'/api/v3/[A-Za-z0-9_{}-]+(?:/[A-Za-z0-9_{}-]+)*\Z')
METHODS = {'GET', 'POST', 'PUT', 'PATCH', 'DELETE', 'HEAD', 'OPTIONS'}
IDENT = re.compile(r'[A-Za-z0-9_.-]{1,128}\Z')
MARKER = re.compile(r'^\s*window\.ZUDOKU_DATA\s*=\s*')
REDIRECT = re.compile(r'window\.location\.href\s*=\s*"(/docs/catalog/[A-Za-z0-9_/-]+)"\s*;')
MAX_BYTES = 24 * 1024 * 1024
MAX_PAGES = 128
UA = 'QXSGateway-Documentation-Research/3.0'


class Number:
    """Точный токен JSON; при записи не превращается в quoted string."""
    def __init__(self, raw):
        self.raw = raw

    def __int__(self):
        return int(self.raw)


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f'повторный JSON key: {key}')
        result[key] = value
    return result


def invalid_number(token):
    raise ValueError(f'недопустимое JSON number: {token}')


DECODER = json.JSONDecoder(object_pairs_hook=unique, parse_int=Number,
                           parse_float=Number, parse_constant=invalid_number)


def encode(value, depth=0):
    if depth > 128:
        raise ValueError('JSON depth limit')
    if isinstance(value, Number):
        return value.raw
    if isinstance(value, dict):
        return '{' + ','.join(json.dumps(k, ensure_ascii=False) + ':' +
                              encode(v, depth+1) for k, v in sorted(value.items())) + '}'
    if isinstance(value, list):
        return '[' + ','.join(encode(v, depth+1) for v in value) + ']'
    return json.dumps(value, ensure_ascii=False, allow_nan=False)


def digest(value):
    return sha256(encode(value).encode('utf-8')).hexdigest()


def load(path):
    with path.open('rb') as f:
        data = f.read(MAX_BYTES+1)
    if len(data) > MAX_BYTES:
        raise ValueError(f'file too large: {path}')
    return DECODER.decode(data.decode('utf-8'))


def save(path, value):
    # Выходной каталог создаётся один раз; существующий отчёт не перезаписываем.
    with path.open('x', encoding='utf-8') as f:
        f.write(encode(value)+'\n')


def group_of(url):
    p = urlsplit(url)
    if p.scheme != 'https' or p.netloc != HOST or p.query or p.fragment:
        return None
    m = GROUP.fullmatch(p.path)
    if not m or m[1] == 'classic' or m[1].startswith('classic-'):
        return None
    return m[1]


def endpoint(method, path):
    if not isinstance(method, str) or method.upper() not in METHODS:
        raise ValueError('invalid REST method')
    if not isinstance(path, str) or not CURRENT.fullmatch(path):
        raise ValueError('endpoint outside confirmed UTA V3 scope')
    return method.upper(), path


def join_group(base, path):
    if not isinstance(path, str):
        return None
    url = urljoin(base, path.split('#', 1)[0])
    group = group_of(base)
    return url if group and group_of(url) == group else None


class HTML(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=False)
        self.links = set()
        self.scripts = []
        self.inside = False
        self.parts = []

    def handle_starttag(self, tag, attrs):
        if tag == 'a':
            href = dict(attrs).get('href')
            if href:
                self.links.add(href)
        if tag == 'script':
            self.inside = True
            self.parts = []

    def handle_data(self, data):
        if self.inside:
            self.parts.append(data)

    def handle_endtag(self, tag):
        if tag == 'script' and self.inside:
            data = ''.join(self.parts)
            if MARKER.match(data):
                self.scripts.append(data)
            self.inside = False


def parse_html(html):
    p = HTML()
    p.feed(html)
    p.close()
    return p


def embedded(parsed):
    if not parsed.scripts:
        return None
    if len(parsed.scripts) != 1:
        raise ValueError('ambiguous ZUDOKU_DATA')
    text = parsed.scripts[0]
    result, end = DECODER.raw_decode(text, MARKER.match(text).end())
    if text[end:].strip() not in ('', ';') or not isinstance(result, dict):
        raise ValueError('invalid ZUDOKU_DATA')
    if not isinstance(result.get('queries'), list):
        raise ValueError('missing queries')
    return result


def nav_links(items, base):
    result = set()
    for item in items:
        if not isinstance(item, dict):
            continue
        link = item.get('link') or {}
        for path in (item.get('to'), link.get('path') if isinstance(link, dict) else None):
            url = join_group(base, path)
            if url:
                result.add(url)
        children = item.get('items') or []
        if isinstance(children, list):
            result.update(nav_links(children, base))
    return result


class Group:
    def __init__(self, name):
        self.name = name
        self.nav = {}
        self.ops = {}
        self.links = set()
        self.excluded = set()
        self.pages = set()
        self.nav_seen = False

    @staticmethod
    def identity(op):
        oid = op.get('operationId')
        if not isinstance(oid, str) or not IDENT.fullmatch(oid):
            raise ValueError('invalid operation ID')
        return oid, endpoint(op.get('method'), op.get('path'))

    def ingest(self, url, html):
        if group_of(url) != self.name:
            raise ValueError('cross-group document')
        parsed = parse_html(html)
        self.links.update(x for href in parsed.links if (x := join_group(url, href)))
        data = embedded(parsed)
        if data is None:
            for path in REDIRECT.findall(html):
                target = join_group(url, path)
                if target:
                    self.links.add(target)
            return
        self.pages.add(url)
        for query in data['queries']:
            key = query.get('queryKey')
            if not isinstance(key, list) or not key or not isinstance(key[0], str):
                continue
            payload = (query.get('state') or {}).get('data')
            if key[0] == 'plugin-navigation' and isinstance(payload, list):
                self.links.update(nav_links(payload, url))
            if not isinstance(payload, dict) or not isinstance(payload.get('schema'), dict):
                continue
            schema = payload['schema']
            if key[0].startswith('query GetNavigationOperations('):
                self.nav_seen = True
                for tag in schema.get('tags') or []:
                    for op in tag.get('operations') or []:
                        oid, identity = self.identity(op)
                        value = (identity, tag['slug'], op['slug'])
                        if oid in self.nav and self.nav[oid] != value:
                            raise ValueError(f'navigation conflict: {oid}')
                        self.nav[oid] = value
            if key[0].startswith('query OperationsForTag('):
                tag = schema.get('tag') or {}
                for op in tag.get('operations') or []:
                    oid, identity = self.identity(op)
                    if op.get('deprecated') is True:
                        self.excluded.add(oid)
                        continue
                    if not isinstance(op.get('responses'), list) or not op['responses'] or not isinstance(op.get('parameters'), list):
                        raise ValueError(f'incomplete source operation: {oid}')
                    if oid in self.excluded:
                        raise ValueError(f'conflicting deprecation: {oid}')
                    record = self.ops.get(oid)
                    if record:
                        if record['sha256'] != digest(op) or record['tag'] != tag['name']:
                            raise ValueError(f'operation conflict: {oid}')
                        if url not in record['source_urls']:
                            record['source_urls'].append(url)
                    else:
                        self.ops[oid] = {'profile':'uta-v3', 'group':self.name, 'id':oid,
                                         'method':identity[0], 'path':identity[1], 'tag':tag['name'],
                                         'source_urls':[url], 'source_operation':op, 'sha256':digest(op),
                                         'executable':False, 'state':'EXTRACTED_NOT_REVIEWED'}

    def verify(self):
        if not self.nav_seen or not self.nav or not self.ops:
            raise ValueError(f'empty group/navigation: {self.name}')
        if set(self.ops) & self.excluded:
            raise ValueError(f'deprecation conflict: {self.name}')
        if set(self.nav) != set(self.ops) | self.excluded:
            raise ValueError(f'{self.name}: missing={sorted(set(self.nav)-set(self.ops)-self.excluded)}, '
                             f'extra={sorted((set(self.ops)|self.excluded)-set(self.nav))}')
        for oid, op in self.ops.items():
            if self.nav[oid][0] != (op['method'], op['path']):
                raise ValueError(f'method/path conflict: {oid}')
        return sorted(self.ops.values(), key=lambda o:o['id'])


class Redirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not (req.full_url == CATALOG and newurl == CATALOG) and not (group_of(req.full_url) and group_of(newurl) == group_of(req.full_url)):
            raise ValueError('redirect outside approved documentation scope')
        return super().redirect_request(req, fp, code, msg, headers, newurl)


class Fetcher:
    def __init__(self, delay):
        self.opener = build_opener(Redirect())
        self.delay = delay
        self.last = 0.0
        self.robots = RobotFileParser()
        self.robots.parse(self._read(f'https://{HOST}/robots.txt', 'text/plain').splitlines())
        self.delay = max(self.delay, self.robots.crawl_delay(UA) or 0)
        rate = self.robots.request_rate(UA)
        if rate and rate.requests > 0:
            self.delay = max(self.delay, rate.seconds / rate.requests)

    def _read(self, url, accept):
        time.sleep(max(0.0, self.delay-(time.monotonic()-self.last)))
        self.last = time.monotonic()
        with self.opener.open(Request(url, headers={'User-Agent':UA,'Accept':accept,
                                                   'Accept-Encoding':'identity'}), timeout=30) as reply:
            if reply.geturl() != url:
                if not group_of(url) or group_of(reply.geturl()) != group_of(url):
                    raise ValueError('unexpected redirect')
            raw = reply.read(MAX_BYTES+1)
        if len(raw) > MAX_BYTES:
            raise ValueError('HTTP document size limit')
        return raw.decode('utf-8')

    def get(self, url):
        if url != CATALOG and not group_of(url):
            raise ValueError('unexpected documentation URL')
        if not self.robots.can_fetch(UA, url):
            raise ValueError(f'robots.txt disallows {url}')
        return self._read(url,'text/html')


def collect(fetch, groups):
    # Источник перечня групп — актуальная UTA landing page; старый manifest
    # только даёт проверенные прямые ссылки, но не ограничивает новый список.
    root = parse_html(fetch(CATALOG))
    discovered = defaultdict(set)
    for href in root.links:
        url = urljoin(CATALOG, href.split('#',1)[0])
        name = group_of(url)
        if name:
            discovered[name].add(url)
    if not discovered:
        raise ValueError('UTA catalog group list absent')
    prior = {g['group']:g for g in groups}
    result = {}
    for name in sorted(discovered):
        g = Group(name)
        urls = set(discovered[name])
        direct = prior.get(name,{}).get('direct_source')
        if direct and group_of(direct)==name:
            urls.add(direct)
        todo = deque(sorted(urls))
        seen = set()
        while todo:
            url = todo.popleft()
            if url in seen:
                continue
            if len(seen) >= MAX_PAGES:
                raise ValueError(f'{name}: page cap reached')
            seen.add(url)
            g.ingest(url,fetch(url))
            # Обходим все найденные страницы текущей группы, даже если
            # первая порция навигации уже совпала с контрактами.
            todo.extend(sorted(g.links-seen-set(todo)))
        result[name] = g.verify()
        print(f'{name}: {len(result[name])} current REST records', flush=True)
    return result


def baseline(exchange):
    root = exchange/'research/contracts'
    manifest = load(root/'manifest.json')
    groups = load(root/'groups.json')
    group_meta = {g['group']:g for g in groups}
    if len(group_meta)!=len(groups):
        raise ValueError('duplicate group metadata')
    records = {}
    for group in manifest['groups']:
        name = group['group']
        if name in records or not re.fullmatch(r'[a-z0-9-]+',name) or group['file']!=f'groups/{name}.json':
            raise ValueError('invalid manifest group')
        rows = load(root/group['file'])
        meta = group_meta[name]
        if len(rows)!=int(group['contracts']) or len(rows)!=int(meta['structured_count']) or len(rows)!=int(meta['navigation_count']) or meta['missing_operation_ids'] or meta['extra_operation_ids']:
            raise ValueError(f'group count/navigation mismatch: {name}')
        ids = set()
        for row in rows:
            op = row['source_operation']
            if row['profile']!='uta-v3' or row['group']!=name or row['executable'] is not False or op.get('deprecated') is True:
                raise ValueError('invalid current corpus record')
            if endpoint(row['method'],row['path'])!=endpoint(op['method'],op['path']) or row['id']!=op['operationId'] or row['id'] in ids:
                raise ValueError('corpus identity mismatch')
            ids.add(row['id'])
        records[name]=rows
    if set(records)!=set(group_meta):
        raise ValueError('manifest group coverage mismatch')
    return records,groups


def by_record(groups):
    return {(name,r['id']):r for name,rows in groups.items() for r in rows}


def compare(old,new):
    a,b=by_record(old),by_record(new)
    return {'added': sorted(set(b)-set(a)), 'removed': sorted(set(a)-set(b)),
            'changed':sorted(k for k in set(a)&set(b) if digest(a[k]['source_operation'])!=digest(b[k]['source_operation']))}


def ledger(exchange,records):
    by_key=defaultdict(list)
    for row in by_record(records).values():
        by_key[endpoint(row['method'],row['path'])].append(row)
    manifest=load(exchange/'manifest.json')
    coverage_rows=load(exchange/manifest['coverage'])
    coverage={r['id']:r for r in coverage_rows}
    if len(coverage)!=len(coverage_rows):
        raise ValueError('duplicate runtime coverage ID')
    # Alias — не новая операция. Сверяем каждую пару с зафиксированным
    # корпусом, сохраняя различающиеся исходные записи для ревью.
    aliases=load(exchange/'research/contracts/aliases.json')
    alias_keys={}
    for a in aliases:
        key=endpoint(a['method'],a['path'])
        if a['profile']!='uta-v3' or key in alias_keys:
            raise ValueError('invalid alias identity')
        alias_keys[key]=sorted((r['group'],r['id']) for r in a['records'])
    observed={k:sorted((r['group'],r['id']) for r in v) for k,v in by_key.items() if len(v)>1}
    if observed!=alias_keys:
        raise ValueError('source alias inventory mismatch')
    runtime=defaultdict(list)
    runtime_ids=set()
    for file in manifest['operations']:
        for op in load(exchange/file):
            if op['profile'] not in ('uta-v3','uta-v3-demo'):
                raise ValueError('obsolete/unapproved runtime profile')
            key=endpoint(op['method'],op['path'])
            if key not in by_key or op['id'] not in coverage or op['id'] in runtime_ids:
                raise ValueError(f'runtime operation missing source/coverage or duplicate: {key}')
            runtime_ids.add(op['id'])
            runtime[key].append({'id':op['id'],'catalog_status':coverage[op['id']]['status']})
    if runtime_ids!=set(coverage):
        raise ValueError('runtime coverage includes absent operations')
    out=[]
    for key,rows in sorted(by_key.items()):
        out.append({'profile':'uta-v3','method':key[0],'path':key[1],
                    'source_records':[{'group':r['group'],'id':r['id'],'source_urls':r['source_urls'],
                                       'source_sha256':digest(r['source_operation']),
                                       'review_flags':r.get('review_flags',[])} for r in rows],
                    'runtime_records':runtime[key],
                    'review_state':'REVIEW_REQUIRED', 'executable':False})
    # Данные сайта прежнего формата не являются устаревшим API, если
    # описывают тот же подтверждённый V3 method/path. Не переносим
    # несовпадающие evidence в список операций.
    unmatched=[]
    for r in load(exchange/'research/contracts/legacy-evidence.json'):
        key=endpoint(r['method'],r['path'])
        if key not in by_key:
            unmatched.append({'method':key[0],'path':key[1], 'state':'SOURCE_CONFLICT_NOT_EXECUTABLE'})
    protocols=load(exchange/'research/contracts/protocols.json')
    audit=load(exchange/'research/contracts/protocol-audit.json')
    return {'kind':'BITGET_STAGE7_REVIEW_LEDGER','activated':False,
            'full_review_complete':False,'rest_groups':len(records),
            'rest_source_records':sum(map(len,records.values())),'rest_unique':len(out),
            'rest_alias_keys':len(alias_keys),
            'group_counts':{k:len(v) for k,v in sorted(records.items())},
            'rest_catalogued':sum(bool(x['runtime_records']) for x in out),
            'rest_uncatalogued':sum(not x['runtime_records'] for x in out),
            'rest':out,'unmatched_uta_evidence':unmatched,
            'protocol_documents':[{'source':p['source'],'review_state':'REVIEW_REQUIRED'} for p in protocols],
            'ws_examples':int(audit['ws_example_count']), 'sbe_current':audit['current_xml'],
            'mcp_tools_verified':audit['live_mcp_tools_verified']}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--exchange',type=Path,default=ROOT/'exchanges/bitget')
    p.add_argument('--output',type=Path,required=True,help='новый каталог отчёта, вне runtime')
    p.add_argument('--refresh',action='store_true')
    p.add_argument('--delay',type=float,default=1.0)
    args=p.parse_args()
    if not 1<=args.delay<=60:
        p.error('--delay must be between 1 and 60')
    output=args.output.resolve()
    exchange=args.exchange.resolve()
    if output.is_relative_to(exchange) or exchange.is_relative_to(output):
        p.error('output must be outside exchange catalog')
    try:
        records,groups=baseline(exchange)
        result=ledger(exchange,records)
        output.mkdir(parents=True,exist_ok=False)
        save(output/'review-ledger.json',result)
        summary={k:v for k,v in result.items() if k not in ('rest','protocol_documents')}
        print(encode(summary),flush=True)
        if args.refresh:
            fresh=collect(Fetcher(args.delay).get,groups)
            diff=compare(records,fresh)
            save(output/'current-rest.json',{'profile':'uta-v3','retrieved_at':datetime.now(timezone.utc).isoformat(),
                                              'activated':False,'groups':fresh})
            # tuples используются только в compare; сериализуем JSON lists.
            save(output/'rest-diff.json',{k:[list(x) for x in v] for k,v in diff.items()})
            if any(diff.values()):
                print('REVIEW REQUIRED: source changes; accepted corpus unchanged',file=sys.stderr)
                return 2
        print('SOURCE INVENTORY CHECKED; semantic review/execution not accepted')
        return 0
    except (OSError,ValueError,TypeError,KeyError,RecursionError) as exc:
        print(f'BITGET DOCUMENTATION FAILED: {exc}',file=sys.stderr)
        return 1


if __name__=='__main__':
    raise SystemExit(main())
