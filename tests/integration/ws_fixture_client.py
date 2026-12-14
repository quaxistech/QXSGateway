#!/usr/bin/env python3
"""Bounded real-socket test client for IPC WebSocket integration tests.

The reader remains active during blocking HTTP/CLI calls. This models an
ordinary streaming application, rather than accidentally testing slow-client
backpressure while asserting that the client stays connected. No data/control
messages are silently discarded. Unexpected close, malformed frames, queue
exhaustion and transport errors fail the test, with protocol diagnostics.
"""
import base64
from collections import deque
import hashlib
import json
import os
import socket
import struct
import threading
import time

MAX_MESSAGE = 1024 * 1024
MAX_MESSAGES = 4096
MAX_BUFFER = 16 * 1024 * 1024


class ProtocolError(RuntimeError):
    pass


class WebSocketClosed(RuntimeError):
    def __init__(self, code, reason):
        self.code = code
        self.reason = reason
        super().__init__(f'WebSocket CLOSE code={code}, reason={reason!r}')


def require(condition, message):
    if not condition:
        raise ProtocolError(message)


def read_exact(sock, n):
    result = bytearray()
    while len(result) < n:
        piece = sock.recv(n - len(result))
        if not piece:
            raise EOFError(f'WebSocket EOF ({len(result)}/{n} bytes)')
        result.extend(piece)
    return bytes(result)


def client_frame(opcode, payload):
    require(len(payload) < MAX_MESSAGE, 'outbound fixture message too large')
    mask = os.urandom(4)
    n = len(payload)
    size = (bytes([0x80 | n]) if n < 126 else
            b'\xfe' + struct.pack('!H', n) if n < 65536 else
            b'\xff' + struct.pack('!Q', n))
    return bytes([0x80 | opcode]) + size + mask + bytes(v ^ mask[i % 4] for i, v in enumerate(payload))


def decode_message(opcode, raw):
    if opcode == 2:
        require(len(raw) >= 4, 'binary prefix missing')
        size = struct.unpack('!I', raw[:4])[0]
        require(0 < size <= 65536 and size <= len(raw) - 4, 'binary metadata length')
        obj = json.loads(raw[4:4 + size])
        require(isinstance(obj, dict) and obj.get('format') == 'binary', 'binary format')
        obj['payload'] = raw[4 + size:]
    else:
        obj = json.loads(raw.decode('utf-8'))
    require(isinstance(obj, dict), 'IPC message must be a JSON object')
    return obj


class BufferedWebSocket:
    """One reader thread, serialized writes, ordered bounded inbox.

    settimeout() applies only to the caller's wait for the next message;
    it cannot interrupt a partially received wire frame. Shutdown unblocks
    the worker even when there is no data. The peer-close handshake is explicit.
    """
    def __init__(self, sock, *, max_messages=MAX_MESSAGES, max_buffer=MAX_BUFFER):
        self._sock = sock
        self._sock.settimeout(None)
        self._timeout = 5.0
        self._max_messages = max_messages
        self._max_buffer = max_buffer
        self._inbox = deque()
        self._bytes = 0
        self._condition = threading.Condition()
        self._write_lock = threading.Lock()
        self._failure = None
        self._failure_observed = False
        self._stopping = False
        self._closed = False
        self._thread = threading.Thread(target=self._receive, name='fixture-ws-reader', daemon=True)
        self._thread.start()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, _exc, _traceback):
        self.close()
        # Do not let an asynchronous failure disappear at a successful test
        # boundary. Expected peer CLOSE must have been explicitly observed.
        if exc_type is None and self._failure is not None and not self._failure_observed:
            raise self._failure

    def settimeout(self, seconds):
        self._timeout = seconds

    def _send(self, opcode, payload):
        frame = client_frame(opcode, payload)
        with self._write_lock:
            self._sock.sendall(frame)

    def send_json(self, obj):
        with self._condition:
            if self._failure is not None:
                raise self._failure
            require(not self._stopping, 'fixture WebSocket already stopped')
        self._send(1, json.dumps(obj).encode('utf-8'))

    def _receive(self):
        fragmented = None
        message = bytearray()
        try:
            while True:
                head = read_exact(self._sock, 2)
                final = bool(head[0] & 0x80)
                opcode = head[0] & 0x0f
                label = f'header={head.hex()} opcode={opcode}'
                require(not head[0] & 0x70 and not head[1] & 0x80, 'RSV/MASK set by server: ' + label)
                require(opcode in (0, 1, 2, 8, 9, 10), 'unknown opcode: ' + label)
                n = head[1] & 0x7f
                if opcode >= 8:
                    require(final and n <= 125, 'invalid control frame: ' + label)
                if n == 126:
                    n = struct.unpack('!H', read_exact(self._sock, 2))[0]
                    require(n >= 126, 'nonminimal frame length: ' + label)
                elif n == 127:
                    n = struct.unpack('!Q', read_exact(self._sock, 8))[0]
                    require(65536 <= n < 2**63, 'invalid/nonminimal frame length: ' + label)
                require(n < MAX_MESSAGE, 'oversized frame: ' + label)
                if opcode < 8:
                    require(len(message) + n < MAX_MESSAGE, 'oversized fragmented message')
                raw = read_exact(self._sock, n)
                if opcode == 8:
                    require(n != 1, 'invalid close payload')
                    code = struct.unpack('!H', raw[:2])[0] if n else None
                    reason = raw[2:].decode('utf-8') if n else ''
                    if code is not None:
                        require(code in (1000, 1001, 1002, 1003, 1007, 1008, 1009, 1010, 1011, 1012, 1013, 1014)
                                or 3000 <= code <= 4999, f'invalid close code {code}')
                    # Confirm the handshake, even if the foreground is waiting
                    # on a different IPC call. Never interpret CLOSE as data.
                    try:
                        self._send(8, raw)
                    except OSError:
                        pass
                    raise WebSocketClosed(code, reason)
                if opcode == 9:
                    self._send(10, raw)
                    continue
                if opcode == 10:
                    continue
                if opcode == 0:
                    require(fragmented is not None, 'unexpected continuation: ' + label)
                else:
                    require(fragmented is None, 'new data during fragmented message: ' + label)
                    fragmented = opcode
                message.extend(raw)
                if not final:
                    continue
                obj = decode_message(fragmented, bytes(message))
                size = len(message)
                fragmented = None
                message.clear()
                with self._condition:
                    if self._stopping:
                        return
                    require(len(self._inbox) < self._max_messages and self._bytes + size <= self._max_buffer,
                            f'fixture reader backlog exceeded: {len(self._inbox)} messages, {self._bytes} bytes')
                    self._inbox.append((obj, size))
                    self._bytes += size
                    self._condition.notify_all()
        except Exception as exc:
            with self._condition:
                if not self._stopping:
                    self._failure = exc
                self._condition.notify_all()
            # Protocol/queue error: close the underlying connection instead
            # of pretending it is still draining. Peer CLOSE already echoed.
            if not isinstance(exc, WebSocketClosed):
                try:
                    self._sock.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

    def read_json(self):
        deadline = time.monotonic() + self._timeout if self._timeout is not None else None
        with self._condition:
            while True:
                # Preserve actual wire order including data before a CLOSE.
                if self._inbox:
                    obj, size = self._inbox.popleft()
                    self._bytes -= size
                    return obj
                if self._failure is not None:
                    self._failure_observed = True
                    raise self._failure
                if self._stopping:
                    raise RuntimeError('fixture WebSocket stopped')
                remaining = None if deadline is None else deadline - time.monotonic()
                if remaining is not None and remaining <= 0:
                    raise TimeoutError('no IPC WebSocket message before deadline')
                self._condition.wait(remaining)

    def close(self):
        with self._condition:
            if self._closed:
                return
            self._closed = self._stopping = True
            self._condition.notify_all()
        try:
            self._sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self._thread.join(timeout=5)
        self._sock.close()
        require(not self._thread.is_alive(), 'fixture reader did not terminate')


def ws_connect(path, auth=None):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(5)
    try:
        sock.connect(str(path))
        key = base64.b64encode(os.urandom(16)).decode('ascii')
        request = ('GET /v1/stream HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                   f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n' +
                   (f'Authorization: {auth}\r\n' if auth else '') + '\r\n')
        sock.sendall(request.encode('ascii'))
        response = bytearray()
        while not response.endswith(b'\r\n\r\n'):
            response.extend(read_exact(sock, 1))
            require(len(response) < 8192, 'oversized upgrade')
        lines = response.decode('iso-8859-1').split('\r\n')
        require(lines[0].startswith('HTTP/1.1 101 '), 'upgrade failed: ' + lines[0])
        headers = {}
        for line in lines[1:]:
            if not line:
                continue
            name, sep, value = line.partition(':')
            require(bool(sep), 'malformed upgrade header')
            headers.setdefault(name.strip().lower(), []).append(value.strip())
        expected = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode('ascii')).digest()).decode('ascii')
        require(headers.get('sec-websocket-accept') == [expected], 'invalid WebSocket accept')
        require('websocket' in [part.strip().lower() for part in ','.join(headers.get('upgrade', [])).split(',')], 'missing WebSocket Upgrade')
        require('upgrade' in [part.strip().lower() for part in ','.join(headers.get('connection', [])).split(',')], 'missing Connection Upgrade')
        return BufferedWebSocket(sock)
    except BaseException:
        sock.close()
        raise


def ws_send(sock, obj):
    sock.send_json(obj)


def ws_read(sock):
    return sock.read_json()


def expect_close(sock, validate, *, timeout=8):
    """Only a genuine normal close is an expected ACL-revocation result."""
    deadline = time.monotonic() + timeout
    for _ in range(MAX_MESSAGES + 1):
        sock.settimeout(max(.001, deadline - time.monotonic()))
        try:
            obj = ws_read(sock)
        except WebSocketClosed as exc:
            require(exc.code == 1000, f'expected normal revocation, got {exc}')
            return
        validate(obj)
        require(time.monotonic() < deadline, 'close not received before deadline')
    raise ProtocolError('unbounded backlog before close')
