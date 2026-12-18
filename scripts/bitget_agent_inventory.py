#!/usr/bin/env python3
"""Публичная инвентаризация Agent Hub через штатный gatewayd, без OAuth/торговли.
Не исполняет call из ответа search. Не считает эвристику обхода доказательством полноты.
"""
import argparse
from collections import Counter, deque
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
import zipfile

ROOT = Path(__file__).resolve().parents[1]
EVIDENCE = ROOT / 'research/bitget-agent-hub'
REVIEWED_TOOLS = ROOT / 'exchanges/bitget/ai/tools.json'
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
DOMAIN = re.compile(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,63}(?:/[A-Za-z0-9][A-Za-z0-9_.-]{0,63})?\Z')
ARCHIVE_REPLY = re.compile(r'public-inventory/search-[0-9]{4}\.json\Z')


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
    """Читает данные discovery, не превращая примеры вызовов в команды."""
    names, domains, records, advertised = set(), set(), set(), {}
    for doc in docs:
        if not isinstance(doc, dict):
            continue
        for group in doc.get('groups', []):
            if not isinstance(group, dict):
                continue
            domain = group.get('group')
            if not isinstance(domain, str) or not DOMAIN.fullmatch(domain):
                continue
            domains.add(domain)
            for name in group.get('some', []):
                if isinstance(name, str) and IDENTIFIER.fullmatch(name):
                    names.add(name)
            counts = {kind: group.get(kind + 's') for kind in ('read', 'write')}
            if all(type(count) is int and 0 <= count <= 4096 for count in counts.values()):
                require(domain not in advertised or advertised[domain] == counts, 'conflicting group counts')
                advertised[domain] = counts
        for key in ('results', 'more'):
            for item in doc.get(key, []):
                name = item.get('name') if isinstance(item, dict) else item
                if not isinstance(name, str) or not IDENTIFIER.fullmatch(name):
                    continue
                names.add(name)
                if not isinstance(item, dict):
                    continue
                domain, kind = item.get('group'), item.get('tool')
                if not isinstance(domain, str) or not DOMAIN.fullmatch(domain) or kind not in ('read', 'write'):
                    continue
                domains.add(domain)
                example = item.get('call')
                arguments = example.get('arguments') if isinstance(example, dict) else None
                if (key == 'results' and type(item.get('login')) is bool
                        and isinstance(item.get('params'), list)
                        and isinstance(arguments, dict) and example.get('tool') == kind
                        and arguments.get('name') == name):
                    records.add((domain, kind, name))
    return names, domains, records, advertised


def archived_replies(path):
    with zipfile.ZipFile(path) as archive:
        replies = [entry for entry in archive.infolist() if ARCHIVE_REPLY.fullmatch(entry.filename)]
        require(0 < len(replies) <= 1024 and sum(entry.file_size for entry in replies) <= 128 * 1024 * 1024,
                'unexpected archived inventory size')
        seen = set()
        for entry in sorted(replies, key=lambda e: e.filename):
            require(entry.filename not in seen and entry.file_size <= MAX_REPLY, 'invalid archived reply')
            seen.add(entry.filename)
            yield decode(archive.read(entry))


def collect(call, output, max_queries, extra_names=(), extra_domains=(), pause=6.5, previous=()):
    queue = deque()
    scheduled = set()
    seen_names, seen_domains, records = set(), set(), set()
    advertised = {}
    reused = 0
    errors = []
    unparsed = 0

    def enqueue(query='', domain='', kind=''):
        key = (query, domain, kind)
        if key not in scheduled:
            scheduled.add(key)
            queue.append(key)

    def ingest(ipc):
        require(ipc.get('status') == 'OK', 'gateway search status: ' + str(ipc.get('status')))
        docs = documents(decode(ipc['raw_json']))
        names, domains, details, counts = candidates(docs)
        require(len(seen_names | names) <= 4096 and len(seen_domains | domains) <= 128,
                'discovery candidate limit exceeded')
        require(all(domain not in advertised or advertised[domain] == count for domain, count in counts.items()),
                'conflicting group counts')
        advertised.update(counts)
        return names, domains, details, bool(docs)

    def missing_groups():
        counts = Counter((domain, kind) for domain, kind, _ in records)
        return {domain: {kind: count - counts[domain, kind] for kind, count in expected.items()}
                for domain, expected in advertised.items()
                if any(count != counts[domain, kind] for kind, count in expected.items())}

    for record in previous:
        args = record['arguments']
        if record.get('response', {}).get('status') != 'OK' or args.get('limit') != 10:
            continue
        key = (args['query'], args['domain'], args['kind'])
        if key in scheduled:
            continue
        names, domains, details, parsed = ingest(record['response'])
        if not parsed:
            continue
        scheduled.add(key)
        seen_names.update(names)
        seen_domains.update(domains)
        records.update(details)
        reused += 1

    enqueue()
    enqueue('get started')
    for kind in ('read', 'write'):
        enqueue(kind=kind)
    for domain in sorted(set(SEED_DOMAINS) | set(extra_domains) | missing_groups().keys()):
        seen_domains.add(domain)
        for kind in ('', 'read', 'write'):
            enqueue(domain=domain, kind=kind)
    reviewed = {name for _, _, name in records}
    for name in sorted(set(SEED_NAMES) | set(extra_names) | (seen_names - reviewed)):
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
            names, domains, details, parsed = ingest(ipc)
            if not parsed:
                unparsed += 1
            records.update(details)
            reviewed.update(name for _, _, name in details)
            for name in sorted(names - seen_names):
                seen_names.add(name)
                enqueue(query=name)
            incomplete = missing_groups()
            for group in sorted(domains - seen_domains):
                seen_domains.add(group)
                if group in incomplete or group not in advertised:
                    for kind in ('', 'read', 'write'):
                        enqueue(domain=group, kind=kind)
            consecutive_failures = 0
        except (OSError, RuntimeError, ValueError, KeyError, TypeError, http.client.HTTPException) as e:
            # Не выводим тело ответа/потенциальные credentials в stdout.
            record['error_type'] = type(e).__name__
            errors.append(count)
            consecutive_failures += 1
        save(output / f'search-{count:04d}.json', record)
        # Профиль Agent Hub ограничивает 60 HTTP dispatch/minute. Одна IPC search
        # требует initialize, notification, list, call и close; запас 6.5 s.
        if queue and count < max_queries and consecutive_failures < 3:
            time.sleep(pause)
    incomplete = missing_groups()
    summary = {'requests': count, 'reused_requests': reused, 'failed_requests': errors, 'unparsed_replies': unparsed,
               'queue_remaining': len(queue), 'candidate_names': sorted(seen_names),
               'candidate_domains': sorted(seen_domains), 'records_with_documented_fields': sorted(reviewed),
               'names_without_full_record': sorted(seen_names - reviewed),
               'action_records': [dict(group=domain, tool=kind, name=name) for domain, kind, name in sorted(records)],
               'advertised_group_counts': advertised, 'advertised_group_differences': incomplete,
               'advertised_counts_match': bool(advertised) and seen_domains - {'data'} <= advertised.keys()
               and not incomplete,
               'coverage_proven': False, 'production_operations_approved': 0,
               'scope': 'public search only; input records do not establish output schemas or execution coverage'}
    save(output / 'summary.json', summary)
    return summary


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--daemon', type=Path, default=ROOT / 'build/release/gatewayd')
    p.add_argument('--max-queries', type=int, default=512)
    p.add_argument('--query', action='append', default=[])
    p.add_argument('--domain', action='append', default=[])
    p.add_argument('--resume-archive', type=Path, help='Reuse saved public-inventory/search-NNNN.json replies')
    args = p.parse_args()
    require(1 <= args.max_queries <= 1024, 'max queries must be 1..1024')
    require(all(IDENTIFIER.fullmatch(x) for x in args.query) and all(DOMAIN.fullmatch(x) for x in args.domain),
            'invalid candidate name/domain')
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=False, exist_ok=False)
    contract = decode(REVIEWED_TOOLS.read_bytes())
    contract['operations'] = [entry for entry in contract['operations'] if entry['id'] == OP]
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
                previous = archived_replies(args.resume_archive) if args.resume_archive else ()
                summary = collect(call, output, args.max_queries, args.query, args.domain, previous=previous)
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
