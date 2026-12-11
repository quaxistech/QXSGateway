#!/usr/bin/env python3
"""Loopback TLS/RFC6455 fixture only. No external traffic or system CA changes."""
import base64
import hashlib
import http.server
import pathlib
import ssl
import subprocess
import sys
import tempfile
import threading


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.lock = threading.Lock()
        self.upgrades = 0
        self.messages = 0
        self.rejections = 0


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_GET(self):
        if self.path == "/reject" and self.headers.get("Upgrade", "").lower() == "websocket":
            # Реальный HTTP upgrade отказ. Не используем тело с секретами.
            self.send_response(403)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.flush()
            self.close_connection = True
            with self.server.lock:
                self.server.rejections += 1
            return
        if self.path != "/fixture" or self.headers.get("Upgrade", "").lower() != "websocket":
            self.send_error(400)
            return
        self.connection.settimeout(8)
        key = self.headers["Sec-WebSocket-Key"]
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()).decode("ascii")
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        with self.server.lock:
            self.server.upgrades += 1
        self.close_connection = True
        # Only the small unfragmented masked frames emitted by this fixture
        # test. This code is not a production protocol implementation.
        try:
            for _ in range(2):
                head = self.rfile.read(2)
                if len(head) != 2 or head[0] != 0x81 or not head[1] & 0x80 or (head[1] & 0x7f) >= 126:
                    raise RuntimeError("unexpected fixture WS frame")
                size = head[1] & 0x7f
                mask = self.rfile.read(4)
                payload = self.rfile.read(size)
                if len(mask) != 4 or len(payload) != size:
                    raise RuntimeError("truncated fixture frame")
                raw = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
                with self.server.lock:
                    self.server.messages += 1
                self.wfile.write(bytes([0x82, size]) + raw)
                self.wfile.flush()
            self.rfile.read(1)  # wait for abort/close; bounded timeout
        except (ConnectionError, TimeoutError, ssl.SSLError):
            pass


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: ws_transport_fixture.py TEST_BINARY OPENSSL")
    binary = pathlib.Path(sys.argv[1]).resolve()
    openssl = sys.argv[2]
    with tempfile.TemporaryDirectory(prefix="qxs-wss-") as temp:
        root = pathlib.Path(temp)
        ca = root / "ca.pem"
        cert = root / "server.pem"
        key = root / "server.key"
        (root / "ext.cnf").write_text("subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\n", encoding="ascii")
        commands = [
            [openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-subj", "/CN=QXS WS Test CA",
             "-keyout", str(root / "ca.key"), "-out", str(ca), "-addext", "basicConstraints=critical,CA:TRUE"],
            [openssl, "req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=127.0.0.1", "-keyout", str(key), "-out", str(root / "server.csr")],
            [openssl, "x509", "-req", "-in", str(root / "server.csr"), "-CA", str(ca), "-CAkey", str(root / "ca.key"),
             "-CAcreateserial", "-days", "1", "-extfile", str(root / "ext.cnf"), "-out", str(cert)],
        ]
        for command in commands:
            subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=15)
        with Server() as server:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.minimum_version = ssl.TLSVersion.TLSv1_2
            context.load_cert_chain(cert, key)
            server.socket = context.wrap_socket(server.socket, server_side=True)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                subprocess.run([str(binary), f"wss://127.0.0.1:{server.server_port}/fixture", str(ca)], check=True, timeout=35)
                with server.lock:
                    if (server.upgrades, server.messages, server.rejections) != (1, 2, 1):
                        raise RuntimeError(f"expected 1 upgrade/2 messages/1 refusal, got {server.upgrades}/{server.messages}/{server.rejections}")
            finally:
                server.shutdown()
                worker.join(timeout=5)


if __name__ == "__main__":
    main()
