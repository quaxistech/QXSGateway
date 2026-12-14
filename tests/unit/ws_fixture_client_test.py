#!/usr/bin/env python3
"""Regression of the real-socket IPC test driver (never contacts exchanges)."""
import base64
import hashlib
import json
from pathlib import Path
import socket
import struct
import sys
import threading
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'integration'))
from ws_fixture_client import (BufferedWebSocket, ProtocolError, WebSocketClosed,
                               expect_close, read_exact, ws_connect)


def server_frame(opcode, payload, final=True):
    n = len(payload)
    size = (bytes([n]) if n < 126 else b'\x7e' + struct.pack('!H', n)
            if n < 65536 else b'\x7f' + struct.pack('!Q', n))
    return bytes([(0x80 if final else 0) | opcode]) + size + payload


def read_client_frame(sock):
    head = read_exact(sock, 2)
    if head[1] & 0x80 == 0:
        raise AssertionError('client must mask frames')
    n = head[1] & 0x7f
    if n == 126:
        n = struct.unpack('!H', read_exact(sock, 2))[0]
    elif n == 127:
        n = struct.unpack('!Q', read_exact(sock, 8))[0]
    mask = read_exact(sock, 4)
    raw = read_exact(sock, n)
    return head[0], bytes(v ^ mask[i % 4] for i, v in enumerate(raw))


class FixtureClientTest(unittest.TestCase):
    def pair(self, **kw):
        c, s = socket.socketpair()
        s.settimeout(4)
        client = BufferedWebSocket(c, **kw)
        self.addCleanup(s.close)
        self.addCleanup(client.close)
        return client, s

    def test_real_unix_upgrade_and_accept_validation(self):
        for valid in (True, False):
            with self.subTest(valid=valid), tempfile.TemporaryDirectory() as td:
                path = Path(td) / 'fixture.sock'
                failure = []
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
                    listener.bind(str(path));listener.listen(1);listener.settimeout(4)
                    def serve():
                        try:
                            peer, _ = listener.accept()
                            with peer:
                                peer.settimeout(4)
                                request = bytearray()
                                while not request.endswith(b'\r\n\r\n'):
                                    request.extend(read_exact(peer, 1))
                                headers = dict(line.split(': ', 1) for line in request.decode().split('\r\n')[1:] if line)
                                self.assertEqual(headers['Authorization'], 'Bearer fixture')
                                key = headers['Sec-WebSocket-Key']
                                accept = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
                                if not valid:accept = 'wrong'
                                peer.sendall(('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: '+accept+'\r\n\r\n').encode())
                                if valid:
                                    peer.sendall(server_frame(1,b'{"type":"data"}'))
                                    self.assertEqual(read_client_frame(peer)[0],0x81)
                                    # Keep connection open until the test client exits.
                                    self.assertEqual(peer.recv(1),b'')
                        except BaseException as exc:
                            failure.append(exc)
                    worker = threading.Thread(target=serve);worker.start()
                    try:
                        if valid:
                            with ws_connect(path,'Bearer fixture') as client:
                                self.assertEqual(client.read_json(),{'type':'data'})
                                client.send_json({'type':'ping'})
                        else:
                            with self.assertRaisesRegex(ProtocolError,'invalid WebSocket accept'):
                                ws_connect(path,'Bearer fixture')
                    finally:
                        worker.join(5)
                    self.assertFalse(worker.is_alive())
                    self.assertEqual(failure,[])

    def test_receive_while_foreground_blocked_preserves_all_frames(self):
        client, server = self.pair()
        server.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
        packets = [{'type': 'data', 'sequence': n, 'payload': 'x' * 300} for n in range(500)]
        failure = []
        def write():
            try:
                for item in packets:
                    server.sendall(server_frame(1, json.dumps(item).encode()))
                server.sendall(server_frame(9, b'while-reloading'))
                self.assertEqual(read_client_frame(server), (0x8a, b'while-reloading'))
                server.sendall(server_frame(1, b'{"type":"unsubscribed","request_id":"u"}'))
            except BaseException as exc:
                failure.append(exc)
        worker = threading.Thread(target=write)
        worker.start()
        try:
            # The foreground cannot read until the admin RPC returns. Without
            # an active socket reader the writer blocks on the small buffer.
            worker.join(5)
            self.assertFalse(worker.is_alive(), 'socket blocked during simulated reload')
            self.assertEqual(failure, [])
            self.assertEqual([client.read_json() for _ in packets], packets)
            self.assertEqual(client.read_json(), {'type': 'unsubscribed', 'request_id': 'u'})
        finally:
            if worker.is_alive():
                client.close()
                worker.join(5)

    def test_fragmentation_ping_binary_and_extended_lengths(self):
        client, server = self.pair()
        text = json.dumps({'type': 'data', 'payload': 'é' * 100}, ensure_ascii=False).encode()
        # Split in the middle of a UTF-8 code point.
        split = text.index(b'\xc3') + 1
        server.sendall(server_frame(1, text[:split], False) + server_frame(9, b'ping') +
                       server_frame(0, text[split:]))
        self.assertEqual(read_client_frame(server), (0x8a, b'ping'))
        self.assertEqual(client.read_json(), json.loads(text))
        metadata = b'{"type":"data","format":"binary","sequence":1}'
        payload = b'\x00\xff' * 35000
        raw = struct.pack('!I', len(metadata)) + metadata + payload
        server.sendall(server_frame(2, raw))
        self.assertEqual(client.read_json(), {'type': 'data', 'format': 'binary', 'sequence': 1, 'payload': payload})

    def test_timeout_does_not_destroy_partial_wire_frame(self):
        client, server = self.pair()
        frame = server_frame(1, b'{"type":"data"}')
        server.sendall(frame[:3])
        client.settimeout(.02)
        with self.assertRaises(TimeoutError):
            client.read_json()
        server.sendall(frame[3:])
        client.settimeout(2)
        self.assertEqual(client.read_json(), {'type': 'data'})

    def test_peer_close_has_code_reason_and_masked_echo(self):
        client, server = self.pair()
        payload = struct.pack('!H', 1008) + b'policy'
        server.sendall(server_frame(1, b'{"type":"data"}') + server_frame(8, payload))
        self.assertEqual(read_client_frame(server), (0x88, payload))
        self.assertEqual(client.read_json(), {'type': 'data'})
        with self.assertRaises(WebSocketClosed) as error:
            client.read_json()
        self.assertEqual((error.exception.code, error.exception.reason), (1008, 'policy'))

    def test_expected_revocation_accepts_only_normal_close(self):
        client, server = self.pair()
        payload = struct.pack('!H', 1000)
        server.sendall(server_frame(1, b'{"type":"status"}') + server_frame(8, payload))
        observed = []
        expect_close(client, observed.append)
        self.assertEqual(observed, [{'type': 'status'}])
        self.assertEqual(read_client_frame(server), (0x88, payload))
        other, peer = self.pair()
        peer.sendall(server_frame(8, struct.pack('!H', 1011)))
        with self.assertRaisesRegex(ProtocolError, 'expected normal revocation'):
            expect_close(other, lambda _: None)

    def test_invalid_headers_are_errors_not_silently_ignored(self):
        for raw, reason in [(b'\xc1\x00', 'RSV/MASK'), (b'\x81\x80', 'RSV/MASK'),
                            (b'\x83\x00', 'unknown opcode'), (b'\x09\x00', 'invalid control'),
                            (b'\x89\x7e', 'invalid control'), (b'\x80\x00', 'unexpected continuation'),
                            (b'\x81\x7e\x00\x01', 'nonminimal'), (b'\x88\x01x', 'invalid close')]:
            with self.subTest(raw=raw):
                client, server = self.pair()
                server.sendall(raw)
                with self.assertRaisesRegex(ProtocolError, reason):
                    client.read_json()
                client.close();server.close()

    def test_bounded_inbox_fails_without_losing_received_order(self):
        client, server = self.pair(max_messages=2)
        for n in range(3):
            server.sendall(server_frame(1, json.dumps({'seq': n}).encode()))
        client._thread.join(2)
        self.assertFalse(client._thread.is_alive())
        self.assertEqual(client.read_json(), {'seq': 0})
        self.assertEqual(client.read_json(), {'seq': 1})
        with self.assertRaisesRegex(ProtocolError, 'backlog exceeded'):
            client.read_json()
        other, peer = self.pair(max_buffer=5)
        peer.sendall(server_frame(1, b'{"x":1}'))
        with self.assertRaisesRegex(ProtocolError, 'backlog exceeded'):
            other.read_json()

    def test_unobserved_background_failure_fails_context(self):
        client, server = self.pair()
        with self.assertRaisesRegex(ProtocolError, 'unknown opcode'):
            with client:
                server.sendall(b'\x83\x00')
                client._thread.join(2)
                self.assertFalse(client._thread.is_alive())

    def test_eof_and_shutdown(self):
        client, server = self.pair()
        server.sendall(b'\x81\x08abc')
        server.shutdown(socket.SHUT_RDWR)
        with self.assertRaisesRegex(EOFError, '3/8 bytes'):
            client.read_json()
        other, _ = self.pair()
        other.close()
        self.assertFalse(other._thread.is_alive())


if __name__ == '__main__':
    unittest.main(verbosity=2)
