#!/usr/bin/env python3
"""Проверка offline CLI; никакого подключения к реальным биржам."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


# Полная проверка каталога и каталога всех бирж имеет отдельный бюджет.
# Негативные проверки аргументов сохраняют прежний короткий предел.
CATALOG_TIMEOUT_SECONDS = 60
CLI_TIMEOUT_SECONDS = 20


def run(executable, *args, ok=True):
    full_catalog = ok and bool(args) and args[0] in ("--check-catalog", "--check-catalog-set")
    timeout = CATALOG_TIMEOUT_SECONDS if full_catalog else CLI_TIMEOUT_SECONDS
    result = subprocess.run([str(executable), *map(str, args)], capture_output=True,
                            text=True, timeout=timeout, check=False)
    if (result.returncode == 0) != ok:
        raise RuntimeError(f"unexpected CLI exit {result.returncode}: {result.stderr}")
    return json.loads(result.stdout) if ok else None


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    executable, root = map(Path, sys.argv[1:])
    result = run(executable, "--check-catalog-set", root)
    check(result["exchange_count"] == 5 and result["documented_operations"] == 259,
          "catalog set counts")
    check(result["documented_streams"] == 5 and result["protocol_profiles"] == 39 and result["documented_rpc"] == 1, "protocol counts")
    check(result["executable_operations"] == 0 and result["activated"] is False,
          "inspection must not activate anything")
    entries = {item["exchange"]: item for item in result["exchanges"]}
    check(set(entries) == {"bitget", "binance", "bingx", "bybit", "gate"}, "registered exchanges")
    for exchange, entry in entries.items():
        one = run(executable, "--check-catalog", root / exchange, "--catalog-exchange", exchange)
        check(one == {k: v for k, v in entry.items() if k != "exchange"}, "single/set inspection agreement")
    check(run(executable, "--check-catalog", root / "bitget")["documented_operations"] == 245,
          "backward compatible Bitget inspection")
    run(executable, "--check-catalog", root / "binance", "--catalog-exchange", "bitget", ok=False)
    run(executable, "--check-catalog", root / "binance", "--catalog-exchange", "unknown", ok=False)
    run(executable, "--catalog-exchange", "bitget", ok=False)
    run(executable, "--check-catalog-set", root, "--catalog-exchange", "bitget", ok=False)
    run(executable, "--check-catalog-set", root, "--check-catalog", root / "bitget", ok=False)
    run(executable, "--capture-public-frames", ok=False)
    run(executable, "--probe-ws", root, "--capture-public-frames", ok=False)
    run(executable, "--check-catalog-set", root, "--capture-public-frames", ok=False)
    run(executable, "--probe-ws-bingx", root, "--probe-ws", root, "--capture-public-frames", ok=False)
    with tempfile.TemporaryDirectory() as empty:
        run(executable, "--check-catalog-set", empty, ok=False)
    print("Multi-exchange catalog CLI checks passed")


if __name__ == "__main__":
    main()
