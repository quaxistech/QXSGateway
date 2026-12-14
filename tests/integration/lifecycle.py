#!/usr/bin/env python3
"""Проверка настоящего gatewayd без сети, биржевых API и секретов."""
import json
import pathlib
import select
import signal
import subprocess
import sys
import tempfile


EXE = sys.argv[1]
CONFIG = sys.argv[2]
CATALOG = sys.argv[3]


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


# Проверка каталога читает и валидирует все схемы; под ASan это существенно
# дороже обычных CLI-команд. Отдельный конечный бюджет не меняет таймауты
# запуска/остановки демона и не отменяет проверку кода возврата или JSON.
CATALOG_TIMEOUT_SECONDS = 60
CLI_TIMEOUT_SECONDS = 10


def run(*args, expected=0, timeout=CLI_TIMEOUT_SECONDS):
    result = subprocess.run([EXE, *args], capture_output=True, text=True, timeout=timeout)
    if expected == 0:
        require(result.returncode == 0, f"unexpected exit {result.returncode}: {result.stderr}")
    else:
        require(result.returncode > 0, f"expected controlled failure, got {result.returncode}")
    return result


def running(line):
    state = json.loads(line)
    require(state["phase"] == "RUNNING", "wrong phase")
    require(state["live"] is True and state["ready"] is False, "false readiness")
    require(state["listener_active"] is False and state["catalog_revision"] is None, "false API claim")
    require(set(state["unready_dependencies"]) == {"api_catalog", "incoming_listener"}, "missing dependencies")
    require(state["max_clients"] == 64 and state["max_buffer_bytes"] == 134217728, "wrong defaults")
    require(state["clients"] == state["pending_requests"] == state["buffer_bytes"] == 0, "unexpected reservations")


def stopped(line):
    state = json.loads(line)
    require(state["phase"] == "STOPPED" and state["live"] is False and state["ready"] is False, "not stopped")
    require(state["budget_open"] is False and state["worker_running"] == 0, "not drained")


def signal_test(which):
    # Вывод startup snapshot — handshake после установки signal mask.
    # Нет sleep, угадывающего момент готовности процесса.
    with subprocess.Popen([EXE, "--config", CONFIG], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True) as process:
        try:
            require(process.stdout is not None, "missing stdout")
            readable, _, _ = select.select([process.stdout], [], [], 10)
            require(bool(readable), "startup timeout")
            running(process.stdout.readline())
            process.send_signal(which)
            out, err = process.communicate(timeout=10)
            require(process.returncode == 0, f"shutdown failed: {err}")
            lines = out.splitlines()
            require(len(lines) == 1, "unexpected shutdown output")
            stopped(lines[0])
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)


def main():
    require("0.1.0" in run("--version").stdout, "wrong gateway version")
    require("--check-config" in run("--help").stdout, "missing CLI option")
    run(expected=1)
    checked = json.loads(run("--check-catalog", CATALOG, timeout=CATALOG_TIMEOUT_SECONDS).stdout)
    review = json.loads((pathlib.Path(CATALOG) / "research/contracts/rest-execution-review.json").read_text())
    require(checked["catalog_revision"] == review["revision"] and checked["documented_operations"] == len(review["records"]) and checked["executable_operations"] == 0
            and checked["activated"] is False, "false catalog readiness")
    run("--check-catalog", CATALOG, "--config", CONFIG, expected=1)
    run("--check-catalog", CATALOG, "--diagnostics", expected=1)
    run("--config", CONFIG, "--check-config", "--diagnostics", expected=1)
    secret_marker = "PRIVATE_MARKER_NOT_FOR_LOG"
    result = run("--" + secret_marker, expected=1)
    require(secret_marker not in result.stderr and secret_marker not in result.stdout, "argv leaked")
    with tempfile.TemporaryDirectory() as directory:
        path = pathlib.Path(directory) / "config.json"
        result = run("--check-catalog", str(pathlib.Path(directory) / secret_marker), expected=1)
        require(secret_marker not in result.stderr and secret_marker not in result.stdout, "catalog path leaked")
        path.write_text(json.dumps({"schema_version": 1, secret_marker: "secret"}), encoding="utf-8")
        result = run("--config", str(path), "--check-config", expected=1)
        require(secret_marker not in result.stderr and secret_marker not in result.stdout, "config leaked")
    require(run("--config", CONFIG, "--check-config").stdout.strip() == "Configuration OK", "check failed")
    result = run("--config", CONFIG, "--diagnostics")
    lines = result.stdout.splitlines()
    require(len(lines) == 2, "wrong diagnostics count")
    running(lines[0])
    stopped(lines[1])
    signal_test(signal.SIGTERM)
    signal_test(signal.SIGINT)
    print("CLI, configuration inspection and both shutdown signals passed")


if __name__ == "__main__":
    main()
