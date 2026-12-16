#!/usr/bin/env python3
"""Публичная инвентаризация Agent Hub через штатный gatewayd, без OAuth/торговли.
Не исполняет call из ответа search. Не считает эвристику обхода доказательством полноты.
"""
import argparse
from collections import deque
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
EVIDENCE = ROOT / 'research/bitget-agent-hub'
OP = 'bitget.uta.mcp.search'
MAX_REPLY = 8 * 1024 * 1024
# Только группы, названные в подтверждённом search descriptor.
SEED_DOMAINS = ('market', 'trade', 'account', 'earn', 'copy_trading', 'data')
# Только примеры точных имён из текущих read/write descriptors.
SEED_NAMES = ('getTickers', 'getAccountAssets', 'crypto_spot_kline',
              'placeOrder', 'cancelOrder', 'setLeverage', 'getOrderDetails',
              'placeStrategyOrder', 'disconnectAgent', 'otherAgentActivity',
              'batchOrder', 'batchCancel', 'batchModifyOrders')
IDENTIFIER = re.compile(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z')


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def unique_pairs(pairs):
    out = {}
    for key, value in pairs:
        require(key not in out, 'duplicate JSON key')
        out[key] = value
    return out


def decode(data):
    return json.loads(data, object_pairs_hook=unique_pairs,
                      parse_constant=lambda _: (_ for _ in ()).throw(ValueError('invalid JSON constant')))


def save(path, doc):
    # Выходной каталог создаётся отдельно, файлы не перезаписываются.
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, 'w', encoding='utf-8') as stream:
        json.dump(doc, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write('\n')


class UnixHTTP(http.client.HTTPConnection):
    def __init__(self, path):
        super().__init__('localhost', timeout=35)
        self.path = str(path)

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self.path)


def request(path, token, route, body=None):
    c = UnixHTTP(path)
    try:
        headers = {'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'}
        c.request('GET' if body is None else 'POST', route,
                  body=None if body is None else json.dumps(body), headers=headers)
        r = c.getresponse()
        raw = r.read(MAX_REPLY + 1)
        require(len(raw) <= MAX_REPLY, 'IPC response too large')
        obj = decode(raw)
        require(isinstance(obj, dict), 'invalid IPC response')
        return r.status, obj
    finally:
        c.close()


def documents(envelope):
    """Только JSON из текущего MCP result; обычный текст сохраняется в RAW."""
    require(isinstance(envelope, dict) and envelope.get('jsonrpc') == '2.0', 'invalid RPC envelope')
    result = envelope.get('result')
    require(isinstance(result, dict) and result.get('isError') is not True, 'MCP search error')
    docs = []
    if isinstance(result.get('structuredContent'), (dict, list)):
        docs.append(result['structuredContent'])
    for item in result.get('content', []):
        if isinstance(item, dict) and item.get('type') == 'text' and isinstance(item.get('text'), str):
            try:
                value = decode(item['text'])
            except (ValueError, RuntimeError):
                continue
            if isinstance(value, (dict, list)):
                docs.append(value)
    return docs


def candidates(docs):
    """Имена-кандидаты, а не утверждённые операции. Все идут только в search."""
    names, domains = set(), set()
    details = []
    name_lists = {'more', 'morenames', 'names', 'actions', 'operations', 'results', 'entries', 'matches', 'moreavailable'}
    domain_lists = {'domains', 'groups', 'categories'}

    def add(target, value):
        if isinstance(value, str) and IDENTIFIER.fullmatch(value):
            target.add(value)

    def walk(v, depth=0, context=''):
        if depth > 32:
            return
        if isinstance(v, list):
            for x in v:
                if context in name_lists:
                    add(names, x if isinstance(x, str) else x.get('name') if isinstance(x, dict) else None)
                if context in domain_lists:
                    add(domains, x if isinstance(x, str) else x.get('domain', x.get('name')) if isinstance(x, dict) else None)
                walk(x, depth + 1, context)
        elif isinstance(v, dict):
            if isinstance(v.get('name'), str) and v.get('tool') in ('read', 'write'):
                add(names, v['name'])
                # Полная запись только если присутствуют документированные поля.
                if all(k in v for k in ('login', 'params', 'call', 'notes')):
                    details.append(v['name'])
            for key, value in v.items():
                normalized = key.replace('_', '').replace('-', '').lower()
                if normalized in domain_lists and isinstance(value, dict):
                    for group in value:
                        add(domains, group)
                if normalized in name_lists and isinstance(value, dict):
                    for name, entry in value.items():
                        if isinstance(entry, dict):
                            add(names, name)
                # Не принимаем example call, params или instructions за команды.
                if key not in ('call', 'params', 'notes', 'description'):
                    walk(value, depth + 1, normalized)
    for doc in docs:
        walk(doc)
    return names, domains, set(details)


def collect(call, output, max_queries, extra_names=(), extra_domains=(), pause=6.5):
    queue = deque()
    scheduled = set()
    seen_names, seen_domains, reviewed = set(), set(), set()
    errors = []
    unparsed = 0

    def enqueue(query='', domain='', kind=''):
        key = (query, domain, kind)
        if key not in scheduled:
            scheduled.add(key)
            queue.append(key)

    enqueue()
    enqueue('get started')
    for kind in ('read', 'write'):
        enqueue(kind=kind)
    for domain in (*SEED_DOMAINS, *extra_domains):
        seen_domains.add(domain)
        for kind in ('', 'read', 'write'):
            enqueue(domain=domain, kind=kind)
    for name in (*SEED_NAMES, *extra_names):
        seen_names.add(name)
        enqueue(query=name)
    count = 0
    consecutive_failures = 0
    while queue and count < max_queries and consecutive_failures < 3:
        query, domain, kind = queue.popleft()
        if query in reviewed and not domain and not kind:
            continue
        args = {'query': query, 'domain': domain, 'kind': kind, 'limit': 10}
        count += 1
        record = {'arguments': args}
        try:
            ipc = call(args)
            # RAW хранится строкой; не преобразуем числовые лексемы.
            record['response'] = ipc
            require(ipc.get('status') == 'OK', 'gateway search status: ' + str(ipc.get('status')))
            docs = documents(decode(ipc['raw_json']))
            if not docs:
                unparsed += 1
            names, domains, full = candidates(docs)
            reviewed.update(full)
            require(len(seen_names | names) <= 4096 and len(seen_domains | domains) <= 128, 'discovery candidate limit exceeded')
            for name in sorted(names - seen_names):
                seen_names.add(name)
                enqueue(query=name)
            for group in sorted(domains - seen_domains):
                seen_domains.add(group)
                for k in ('', 'read', 'write'):
                    enqueue(domain=group, kind=k)
            consecutive_failures = 0
        except (OSError, RuntimeError, ValueError, KeyError, TypeError, http.client.HTTPException) as e:
            # Не выводим тело ответа/потенциальные credentials в stdout.
            record['error_type'] = type(e).__name__
            errors.append(count)
            consecutive_failures += 1
        save(output / f'search-{count:04d}.json', record)
        # Профиль r25 ограничивает 60 HTTP dispatch/minute. Одна IPC search
        # требует initialize, notification, list, call и close; запас 6.5 s.
        if queue and count < max_queries and consecutive_failures < 3:
            time.sleep(pause)
    summary = {'requests': count, 'failed_requests': errors, 'unparsed_replies': unparsed,
               'queue_remaining': len(queue), 'candidate_names': sorted(seen_names),
               'candidate_domains': sorted(seen_domains), 'records_with_documented_fields': sorted(reviewed),
               'names_without_full_record': sorted(seen_names - reviewed),
               'coverage_proven': False, 'production_operations_approved': 0,
               'scope': 'public search only; no read/write tool execution; manual semantic review required'}
    save(output / 'summary.json', summary)
    return summary


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--daemon', type=Path, default=ROOT / 'build/release/gatewayd')
    p.add_argument('--max-queries', type=int, default=512)
    p.add_argument('--query', action='append', default=[])
    p.add_argument('--domain', action='append', default=[])
    args = p.parse_args()
    require(1 <= args.max_queries <= 1024, 'max queries must be 1..1024')
    require(all(IDENTIFIER.fullmatch(x) for x in (*args.query, *args.domain)), 'invalid candidate name/domain')
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=False, exist_ok=False)
    contract = decode((EVIDENCE / 'mcp-tools.json').read_bytes())
    revision = decode((ROOT / 'exchanges/bitget/manifest.json').read_bytes())['revision']
    require(contract['catalog_revision'] == revision, 'catalog revision mismatch; review required')
    require(len(contract['operations']) == 1 and contract['operations'][0]['id'] == OP and
            contract['operations'][0]['access'] == 'public' and contract['operations'][0]['effect'] == 'read' and
            contract['operations'][0]['descriptor']['name'] == 'search', 'unexpected review contract')
    save(output / 'reviewed-search.json', contract)
    with tempfile.TemporaryDirectory(prefix='qxg-mcp-') as name:
        directory = Path(name)
        sock = directory / 'g.sock'
        token = secrets.token_hex(32)  # Только локальный IPC principal, не OAuth.
        policy = {'accounts': [], 'account_refs': [], 'credentials': [], 'remote': None,
                  'principals': [{'id': 'inventory', 'uid': os.geteuid(),
                                  'token_sha256': hashlib.sha256(token.encode()).hexdigest(),
                                  'grants': [{'operation': OP, 'effect': 'read'}]}]}
        save(directory / 'mcp-tools.json', contract)
        save(directory / 'access.json', policy)
        with (directory / 'daemon.log').open('wb') as log:
            proc = subprocess.Popen([str(args.daemon.resolve(strict=True)), '--serve', str(directory / 'access.json'),
                                     '--catalog-root', str(ROOT / 'exchanges'), '--socket', str(sock)],
                                    stdout=log, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 30
                while time.monotonic() < deadline:
                    require(proc.poll() is None, 'inventory daemon exited before readiness')
                    try:
                        code, obj = request(sock, token, '/v1/health')
                        if code == 200 and obj.get('ready'):
                            break
                    except (OSError, http.client.HTTPException):
                        pass
                    time.sleep(.1)
                else:
                    raise RuntimeError('inventory daemon not ready')
                code, obj = request(sock, token, '/v1/capabilities')
                require(code == 200 and obj.get('operations') == [OP], 'unexpected capabilities')
                def call(values):
                    _, obj = request(sock, token, '/v1/call', {'request_id': uuid.uuid4().hex,
                                          'operation': OP, 'params': values, 'timeout_ms': 30000})
                    print(json.dumps({'search': values, 'status': obj.get('status')}, ensure_ascii=False), flush=True)
                    return obj
                summary = collect(call, output, args.max_queries, args.query, args.domain)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=35)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                # Лог не экспортируется: возможна локальная диагностика конфигурации.
            require(proc.returncode == 0, 'inventory daemon did not drain normally')
    print(json.dumps({k: summary[k] for k in ('requests', 'failed_requests', 'unparsed_replies', 'queue_remaining', 'coverage_proven')}, ensure_ascii=False))
    return 0 if not summary['failed_requests'] and not summary['queue_remaining'] and not summary['unparsed_replies'] else 2


if __name__ == '__main__':
    raise SystemExit(main())
