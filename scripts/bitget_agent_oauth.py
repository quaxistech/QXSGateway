#!/usr/bin/env python3
"""Операторский OAuth-клиент hosted Bitget Agent Hub; не runtime transport.

Внешние endpoints берутся из RFC 9728/8414 discovery и сверяются с
доверенной политикой. Не выводит токены, код или
verifier. Нет автоматических финансовых операций или вызовов tools.
"""
from __future__ import annotations

import argparse
import base64
import contextlib
import hashlib
import fcntl
import hmac
import http.client
import http.server
import json
import os
import re
import secrets
import ssl
import stat
import tempfile
import time
import urllib.parse as url
import webbrowser
from pathlib import Path

AGENT_ORIGIN = 'https://agent.bitget.com'
RESOURCE = AGENT_ORIGIN + '/mcp'
BITGET_ISSUER = AGENT_ORIGIN + '/oauth'
BITGET_CONSENT = 'https://www.bitget.com/account/center/agent-subaccount-oauth'
MAX_BODY = 4 * 1024 * 1024
MAX_TOKEN = 8192
VERSION = 'QXG-BITGET-AGENT-OAUTH-1'


class OAuthError(Exception):
    """Только безопасные категории, без URL query, ответа или секрета."""


def require(ok, message):
    if not ok:
        raise OAuthError(message)


def unique_object(items):
    out = {}
    for key, value in items:
        require(key not in out, 'duplicate JSON member')
        out[key] = value
    return out


def decode(raw):
    try:
        obj = json.loads(raw, object_pairs_hook=unique_object,
                         parse_constant=lambda _: (_ for _ in ()).throw(OAuthError('non-finite JSON')))
    except (ValueError, UnicodeError, RecursionError):
        raise OAuthError('invalid JSON') from None
    require(isinstance(obj, dict), 'expected JSON object')
    return obj


def https_endpoint(value, allowed):
    require(isinstance(value, str) and 1 <= len(value) <= 4096
            and all(0x21 <= ord(c) <= 0x7e for c in value) and '\\' not in value,
            'invalid HTTPS endpoint')
    try:
        p = url.urlsplit(value)
        origin = f'https://{p.hostname}'
        require(p.scheme == 'https' and p.hostname is not None and not p.username
                and p.password is None and p.port in (None, 443) and not p.fragment
                and p.netloc == p.hostname and origin in allowed,
                'unapproved HTTPS origin')
        require(not any(c in ('.', '..') for c in p.path.split('/')),
                'invalid URL path')
    except ValueError:
        raise OAuthError('invalid HTTPS endpoint') from None
    return p


class Https:
    def __init__(self, origins):
        self.origins = frozenset(origins)
        self.context = ssl.create_default_context()
        self.context.minimum_version = ssl.TLSVersion.TLSv1_2

    def __call__(self, method, endpoint, body=None, headers=None):
        p = https_endpoint(endpoint, self.origins)
        conn = http.client.HTTPSConnection(p.hostname, timeout=15, context=self.context)
        try:
            target = p.path or '/'
            if p.query:
                target += '?' + p.query
            h = {'Accept': 'application/json', 'Accept-Encoding': 'identity', 'Cache-Control': 'no-store'}
            h.update(headers or {})
            conn.request(method, target, body=body, headers=h)
            response = conn.getresponse()
            require(not 300 <= response.status < 400, 'redirect refused')
            require(response.getheader('Content-Encoding', 'identity').lower() == 'identity', 'unexpected response encoding')
            data = response.read(MAX_BODY + 1)
            require(len(data) <= MAX_BODY, 'response too large')
            return response.status, response.getheaders(), data
        except (OSError, http.client.HTTPException, ssl.SSLError):
            raise OAuthError('HTTPS request failed; outcome may be unknown') from None
        finally:
            conn.close()


def get_json(http, endpoint):
    status, _, data = http('GET', endpoint)
    require(status == 200, f'metadata HTTP {status}')
    return decode(data)


def resource_locations(resource=RESOURCE):
    p = url.urlsplit(resource)
    base = f'{p.scheme}://{p.netloc}/.well-known/oauth-protected-resource'
    return [base + p.path.rstrip('/'), base]


def issuer_locations(issuer):
    p = url.urlsplit(issuer)
    base = f'{p.scheme}://{p.netloc}'
    path = p.path.rstrip('/')
    return [base + '/.well-known/oauth-authorization-server' + path,
            base + '/.well-known/openid-configuration' + path,
            issuer.rstrip('/') + '/.well-known/openid-configuration']


def fetch_metadata(http, candidates):
    for endpoint in dict.fromkeys(candidates):
        status, _, data = http('GET', endpoint)
        if status in (404, 405):
            continue
        require(status == 200, f'metadata HTTP {status}')
        return decode(data)
    raise OAuthError('metadata unavailable')


def public_metadata(http, resource_metadata=None):
    if resource_metadata:
        https_endpoint(resource_metadata, http.origins)
    # Если сервер вернул RFC 9728 resource_metadata в WWW-Authenticate,
    # оператор может передать именно этот URL; иначе нормативный well-known.
    candidates = [resource_metadata] if resource_metadata else resource_locations()
    prm = fetch_metadata(http, candidates)
    require(prm.get('resource') == RESOURCE, 'resource metadata identity mismatch')
    issuers = prm.get('authorization_servers')
    require(isinstance(issuers, list) and 1 <= len(issuers) <= 16
            and all(isinstance(s, str) for s in issuers) and len(set(issuers)) == len(issuers),
            'invalid authorization_servers')
    return prm


def server_metadata(http, prm, issuer):
    require(issuer in prm['authorization_servers'], 'issuer not advertised by resource')
    p = https_endpoint(issuer, http.origins)
    require(not p.query, 'issuer contains query')
    doc = fetch_metadata(http, issuer_locations(issuer))
    require(doc.get('issuer') == issuer, 'issuer metadata mismatch')
    if issuer == BITGET_ISSUER:
        # Pin the reviewed endpoints even when extra metadata origins are allowed.
        require(doc.get('authorization_endpoint') == BITGET_CONSENT
                and doc.get('authorization_response_iss_parameter_supported') is True,
                'unexpected Bitget authorization profile')
        for field, suffix in (('token_endpoint', '/token'), ('registration_endpoint', '/register'),
                              ('revocation_endpoint', '/revoke')):
            if field in doc:
                require(doc[field] == issuer + suffix, 'unexpected Bitget OAuth endpoint')
    # Bitget размещает UI согласия на сайте, а OAuth API — на issuer.
    # Этот адрес разрешён только для перехода браузера. Https по умолчанию
    # по-прежнему не отправляет token/registration/revocation на www.
    authorization = doc.get('authorization_endpoint')
    if issuer != BITGET_ISSUER or authorization != BITGET_CONSENT:
        https_endpoint(authorization, http.origins)
    https_endpoint(doc.get('token_endpoint'), http.origins)
    for key in ('registration_endpoint', 'revocation_endpoint'):
        if key in doc:
            https_endpoint(doc[key], http.origins)
    for field, needed, default in (
        ('code_challenge_methods_supported', 'S256', []),
        ('response_types_supported', 'code', []),
        ('grant_types_supported', 'authorization_code', ['authorization_code', 'implicit']),
        ('token_endpoint_auth_methods_supported', 'none', []),
    ):
        advertised = doc.get(field, default)
        require(isinstance(advertised, list) and all(isinstance(v, str) for v in advertised)
                and needed in advertised, 'required OAuth capability unavailable: ' + field)
    require(isinstance(doc.get('authorization_response_iss_parameter_supported', False), bool),
            'invalid issuer callback capability')
    return doc


def b64url(raw):
    return base64.urlsafe_b64encode(raw).decode('ascii').rstrip('=')


def pkce():
    verifier = b64url(secrets.token_bytes(48))
    return verifier, b64url(hashlib.sha256(verifier.encode('ascii')).digest())


def scope_list(scope):
    require(isinstance(scope, str) and len(scope) <= 2048, 'invalid scope')
    values = scope.split(' ') if scope else []
    require(len(values) == len(set(values)) and all(v and all(0x21 <= ord(c) <= 0x7e and c not in ('"', '\\') for c in v) for v in values), 'invalid scope')
    return set(values)


def checked_scope(requested, prm, metadata):
    values = scope_list(requested)
    for doc in (prm, metadata):
        if 'scopes_supported' in doc:
            advertised = doc['scopes_supported']
            require(isinstance(advertised, list) and all(isinstance(v, str) for v in advertised)
                    and values <= set(advertised), 'scope not advertised')
    return requested


def append_query(endpoint, values):
    p = url.urlsplit(endpoint)
    previous = url.parse_qsl(p.query, keep_blank_values=True, strict_parsing=True, max_num_fields=64)
    require(not set(dict(previous)) & values.keys(), 'authorization endpoint query collision')
    return url.urlunsplit(p._replace(query=url.urlencode(previous + list(values.items()))))


def authorization_url(metadata, client_id, redirect, challenge, state, scope):
    values = {'response_type': 'code', 'client_id': client_id, 'redirect_uri': redirect,
              'code_challenge': challenge, 'code_challenge_method': 'S256',
              'state': state, 'resource': RESOURCE}
    if scope:
        values['scope'] = scope
    return append_query(metadata['authorization_endpoint'], values)


def post_form(http, endpoint, fields):
    status, _, raw = http('POST', endpoint, url.urlencode(fields).encode('ascii'),
                          {'Content-Type': 'application/x-www-form-urlencoded'})
    require(status == 200, f'OAuth HTTP {status}')
    return decode(raw)


def token_value(value):
    require(isinstance(value, str) and 0 < len(value) <= MAX_TOKEN
            and all(0x21 <= ord(c) <= 0x7e for c in value), 'invalid token')
    return value


def token_bundle(result, client_id, issuer, scope, uid, previous_refresh=None, now=None):
    require(isinstance(result.get('token_type'), str) and result['token_type'].lower() == 'bearer', 'unsupported token type')
    access = token_value(result.get('access_token'))
    refresh = result.get('refresh_token', previous_refresh)
    if 'refresh_token' in result or refresh is not None:
        refresh = token_value(refresh)
    expires = result.get('expires_in')
    require(type(expires) is int and 1 <= expires <= 366 * 86400, 'invalid or missing expires_in')
    # Не расширяем исходно одобренные scopes; отсутствие scope означает
    # прежний scope, а не произвольное локальное разрешение на trading.
    actual = result.get('scope', scope)
    require(scope_list(actual) <= scope_list(scope), 'unexpected scope expansion')
    return {'format': VERSION, 'resource': RESOURCE, 'issuer': issuer, 'client_id': client_id,
            'account_uid': uid, 'scope': actual, 'access_token': access, 'refresh_token': refresh,
            'expires_at': int(time.time() if now is None else now) + expires}


def protected_parent(path):
    require(path.is_absolute() and not any(p in ('.', '..') for p in path.parts), 'absolute protected path required')
    # Контролируем все компоненты: ни symlink, ни writable чужими parent.
    for p in reversed(path.parent.parents):
        info = p.lstat()
        require(stat.S_ISDIR(info.st_mode) and not stat.S_ISLNK(info.st_mode)
                and (not info.st_mode & 0o022 or (info.st_mode & stat.S_ISVTX and info.st_uid == 0)), 'unsafe parent')
    path.parent.mkdir(mode=0o700, exist_ok=True)
    info = path.parent.lstat()
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid() and not info.st_mode & 0o077,
            'OAuth directory must be owned and 0700')


def secure_read(path):
    protected_parent(path)
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    with os.fdopen(fd, 'rb') as f:
        info = os.fstat(f.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid() and info.st_nlink == 1
                and not info.st_mode & 0o077, 'unsafe secret file')
        raw = f.read(65537)
    require(len(raw) <= 65536, 'secret file too large')
    return decode(raw)


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def secure_write(path, document):
    protected_parent(path)
    if path.exists() or path.is_symlink():
        secure_read(path)
    require(len(json.dumps(document, ensure_ascii=True, separators=(',', ':')).encode()) <= 16384, 'token bundle exceeds CredentialStore limit')
    fd, name = tempfile.mkstemp(prefix='.oauth-', dir=path.parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            os.fchmod(f.fileno(), 0o600)
            json.dump(document, f, ensure_ascii=True, separators=(',', ':'))
            f.flush()
            os.fsync(f.fileno())
        os.replace(name, path)
        sync_directory(path.parent)
    finally:
        with contextlib.suppress(FileNotFoundError):
            os.unlink(name)


@contextlib.contextmanager
def bundle_lock(path):
    protected_parent(path)
    fd = os.open(path.parent / ('.' + path.name + '.lock'), os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        info = os.fstat(fd)
        require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid() and info.st_nlink == 1 and not info.st_mode & 0o077, 'unsafe lock file')
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(fd)


def checked_bundle(path, issuer):
    doc = secure_read(path)
    require(doc.get('format') == VERSION and doc.get('resource') == RESOURCE and doc.get('issuer') == issuer,
            'token bundle binding mismatch')
    token_value(doc.get('access_token'))
    token_value(doc.get('client_id'))
    require(isinstance(doc.get('account_uid'), str)
            and re.fullmatch(r'[0-9]{1,64}', doc['account_uid']), 'invalid bundle identity')
    if doc.get('refresh_token') is not None:
        token_value(doc['refresh_token'])
    scope_list(doc.get('scope'))
    return doc


@contextlib.contextmanager
def callback_listener(state, issuer, port, require_issuer=False):
    result = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass  # Никогда не логируем callback с code/state.

        def do_GET(self):
            try:
                p = url.urlsplit(self.path)
                require(self.headers.get('Host') == f'127.0.0.1:{self.server.server_port}'
                        and p.path == '/oauth/callback' and not p.scheme and not p.netloc
                        and len(self.path) <= 16384, 'invalid callback')
                values = unique_object(url.parse_qsl(p.query, keep_blank_values=True, strict_parsing=True, max_num_fields=16))
                received = values.get('state', '')
                require(received.isascii() and hmac.compare_digest(received, state), 'state mismatch')
                require((not require_issuer and 'iss' not in values) or values.get('iss') == issuer, 'callback issuer mismatch')
                require(not result, 'duplicate callback')
                if 'error' in values:
                    require('code' not in values, 'ambiguous callback')
                    result['denied'] = True
                else:
                    result['code'] = token_value(values.get('code'))
                code, body = 200, b'Authorization response received. Return to the terminal.'
            except (OAuthError, ValueError):
                code, body = 400, b'Invalid authorization response.'
            self.send_response(code)
            self.send_header('Content-Type', 'text/plain; charset=utf-8')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Referrer-Policy', 'no-referrer')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def setup(self):
            self.request.settimeout(3)
            super().setup()

    with http.server.HTTPServer(('127.0.0.1', port), Handler) as server:
        server.timeout = 0.5
        yield server, result, f'http://127.0.0.1:{server.server_port}/oauth/callback'


def register(http, metadata, redirect):
    endpoint = metadata.get('registration_endpoint')
    require(endpoint is not None, 'dynamic client registration not advertised')
    fields = {'client_name': 'QXSGateway', 'redirect_uris': [redirect],
              'grant_types': ['authorization_code'] + (['refresh_token'] if 'refresh_token' in metadata.get('grant_types_supported', []) else []),
              'response_types': ['code'], 'token_endpoint_auth_method': 'none'}
    status, _, raw = http('POST', endpoint, json.dumps(fields).encode(), {'Content-Type': 'application/json'})
    require(status == 201, f'client registration HTTP {status}')
    doc = decode(raw)
    require(doc.get('token_endpoint_auth_method') == 'none' and doc.get('redirect_uris') == [redirect]
            and not doc.get('client_secret'), 'registration binding mismatch')
    return token_value(doc.get('client_id'))


def login(http, prm, metadata, args):
    require(bool(args.client_id) != bool(args.register), 'choose registered client_id or explicit --register')
    require(re.fullmatch(r'[0-9]{1,64}', args.uid) is not None, 'enter selected Agentic account UID')
    scope = checked_scope(args.scope, prm, metadata)
    verifier, challenge = pkce()
    state = b64url(secrets.token_bytes(32))
    with callback_listener(state, metadata['issuer'], args.port, metadata.get('authorization_response_iss_parameter_supported') is True) as (server, result, redirect):
        client = register(http, metadata, redirect) if args.register else token_value(args.client_id)
        location = authorization_url(metadata, client, redirect, challenge, state, scope)
        print('Open the authorization URL in a browser on this machine. Select the intended Agentic account.')
        if args.no_browser or not webbrowser.open(location):
            # URL содержит только public authorization parameters, state и
            # challenge; не code, token или verifier. Не отправлять в чат.
            print(location, flush=True)
        deadline = time.monotonic() + 300
        while not result and time.monotonic() < deadline:
            server.handle_request()
        require('code' in result, 'authorization denied or expired')
        response = post_form(http, metadata['token_endpoint'], {'grant_type': 'authorization_code',
            'client_id': client, 'redirect_uri': redirect, 'code': result.pop('code'),
            'code_verifier': verifier, 'resource': RESOURCE})
    secure_write(args.file, token_bundle(response, client, metadata['issuer'], scope, args.uid))
    print('OAuth token bundle saved in protected file; no tools executed.')


def refresh(http, metadata, path):
    old = checked_bundle(path, metadata['issuer'])
    require('refresh_token' in metadata.get('grant_types_supported', []), 'refresh grant not advertised')
    refresh_token = token_value(old.get('refresh_token'))
    result = post_form(http, metadata['token_endpoint'], {'grant_type': 'refresh_token',
        'client_id': old['client_id'], 'refresh_token': refresh_token, 'resource': RESOURCE})
    secure_write(path, token_bundle(result, old['client_id'], old['issuer'], old['scope'], old['account_uid'], refresh_token))
    print('OAuth token bundle refreshed. Reload the daemon with a new credential generation.')


def revoke(http, metadata, path):
    old = checked_bundle(path, metadata['issuer'])
    endpoint = metadata.get('revocation_endpoint')
    require(endpoint is not None, 'revocation endpoint not advertised; disconnect Agent on Bitget website')
    methods = metadata.get('revocation_endpoint_auth_methods_supported',
                           metadata.get('token_endpoint_auth_methods_supported', []))
    require(isinstance(methods, list) and all(isinstance(m, str) for m in methods)
            and 'none' in methods, 'public client revocation not advertised')
    for key in ('refresh_token', 'access_token'):
        if old.get(key):
            fields = {'token': old[key], 'token_type_hint': key, 'client_id': old['client_id']}
            status, _, _ = http('POST', endpoint, url.urlencode(fields).encode('ascii'), {'Content-Type': 'application/x-www-form-urlencoded'})
            require(status == 200, f'revocation HTTP {status}; disconnect Agent on Bitget website')
            if key == 'refresh_token':
                # Preserve the remaining revocation target across a second-leg failure.
                old[key] = None
                old['expires_at'] = 0
                secure_write(path, old)
    path.unlink()
    sync_directory(path.parent)
    print('Provider accepted revocation requests; local token bundle removed. Revoke daemon grants/reload.')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('metadata', 'login', 'refresh', 'revoke'))
    p.add_argument('--allow-origin', action='append', default=[], help='Explicitly approved HTTPS origin, never inferred')
    p.add_argument('--resource-metadata', help='RFC 9728 URL from the server challenge')
    p.add_argument('--issuer')
    p.add_argument('--client-id')
    p.add_argument('--register', action='store_true')
    p.add_argument('--uid', default='')
    p.add_argument('--scope', default='')
    p.add_argument('--port', type=int, default=0)
    p.add_argument('--no-browser', action='store_true')
    p.add_argument('--file', type=Path)
    args = p.parse_args()
    try:
        origins = {AGENT_ORIGIN, *args.allow_origin}
        for origin in origins:
            require(url.urlsplit(origin).path == '' and not url.urlsplit(origin).query, 'allow-origin must be an origin')
            https_endpoint(origin, origins)
        http = Https(origins)
        prm = public_metadata(http, args.resource_metadata)
        if args.action == 'metadata' and not args.issuer:
            # Только публичные metadata; не включаем HTTP headers, cookies,
            # authorization code, secret или token в диагностический отчёт.
            print(json.dumps({'resource_metadata': prm}, ensure_ascii=False, indent=2))
            return 0
        require(bool(args.issuer), 'explicit advertised --issuer required')
        if args.action != 'metadata':
            require(args.issuer == BITGET_ISSUER, 'unexpected Bitget issuer')
        metadata = server_metadata(http, prm, args.issuer)
        if args.action == 'metadata':
            print(json.dumps({'resource_metadata': prm, 'authorization_server_metadata': metadata}, ensure_ascii=False, indent=2))
            return 0
        require(args.file is not None, '--file required')
        with bundle_lock(args.file):
            if args.action == 'login':
                require(not args.file.exists() and not args.file.is_symlink(), 'existing token bundle; revoke before login')
                login(http, prm, metadata, args)
            elif args.action == 'refresh':
                refresh(http, metadata, args.file)
            else:
                revoke(http, metadata, args.file)
        return 0
    except (OAuthError, OSError, ValueError, TypeError, KeyError) as e:
        print('OAuth operation failed: ' + (str(e) if isinstance(e, OAuthError) else 'local configuration or I/O error'), file=__import__('sys').stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
