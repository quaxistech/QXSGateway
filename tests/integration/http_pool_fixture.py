#!/usr/bin/env python3
"""Реальный loopback TLS, отдельный CA, счётчик TCP-соединений.
Никаких API keys, внешней сети, изменения system trust или /etc/hosts.
"""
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
        self.connections = 0
        self.requests = 0


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        super().setup()
        with self.server.lock:
            self.server.connections += 1
            self.connection_id = self.server.connections

    def do_GET(self):
        with self.server.lock:
            self.server.requests += 1
        valid = self.path == "/exact?symbol=BTC%2FUSDT"
        body = b'{"ok":true}' if valid else b'{"error":"target"}'
        self.send_response(200 if valid else 400)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Connection-Id", str(self.connection_id))
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def log_message(self, *_):
        pass


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: http_pool_fixture.py TEST_BINARY OPENSSL")
    binary = pathlib.Path(sys.argv[1]).resolve()
    openssl = sys.argv[2]
    with tempfile.TemporaryDirectory(prefix="qxs-http-pool-") as temp:
        root = pathlib.Path(temp)
        ca = root / "ca.pem"
        cert = root / "server.pem"
        key = root / "server.key"
        commands = [
            [openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=QXS Test CA", "-keyout", str(root / "ca.key"), "-out", str(ca),
             "-addext", "basicConstraints=critical,CA:TRUE"],
            [openssl, "req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=127.0.0.1",
             "-keyout", str(key), "-out", str(root / "server.csr")],
        ]
        (root / "ext.cnf").write_text("subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\n", encoding="ascii")
        commands.append([openssl, "x509", "-req", "-in", str(root / "server.csr"), "-CA", str(ca),
                         "-CAkey", str(root / "ca.key"), "-CAcreateserial", "-days", "1",
                         "-extfile", str(root / "ext.cnf"), "-out", str(cert)])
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
                origin = f"https://127.0.0.1:{server.server_port}"
                subprocess.run([str(binary), origin, str(ca)], check=True, timeout=30)
                with server.lock:
                    if server.requests != 2 or server.connections != 1:
                        raise RuntimeError(f"expected 2 requests/1 TCP, got {server.requests}/{server.connections}")
            finally:
                server.shutdown()
                worker.join(timeout=5)


if __name__ == "__main__":
    main()
