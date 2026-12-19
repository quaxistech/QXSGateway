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
    review = json.loads((root / "bitget/research/contracts/rest-execution-review.json").read_text())
    bingx = json.loads((root / "bingx/coverage.json").read_text())
    bybit = json.loads((root / "bybit/coverage.json").read_text())
    deferred = [row for name in ("binance", "gate") for row in json.loads((root / name / "coverage.json").read_text())]
    bingx_live = json.loads((root / "bingx/live-market-evidence.json").read_text())
    count = len(review["records"])
    result = run(executable, "--check-catalog-set", root)
    check(result["exchange_count"] == 5 and result["documented_operations"] == count + len(bingx) + len(bybit) + len(deferred),
          "catalog set counts")
    check(result["documented_streams"] == 44 and result["protocol_profiles"] == 42 and result["documented_rpc"] == 1, "protocol counts")
    check(result["executable_operations"] == 0 and result["activated"] is False,
          "inspection must not activate anything")
    reviewed = [*review["records"], *bingx, *bybit]
    check(result["live_verified_operations"] == sum(row["status"] == "LIVE_VERIFIED" for row in reviewed), "reviewed live evidence")
    check(result["access_required_operations"] == sum(row["status"] == "ACCESS_REQUIRED" for row in review["records"]),
          "reviewed offline operations requiring access")
    entries = {item["exchange"]: item for item in result["exchanges"]}
    check(set(entries) == {"bitget", "binance", "bingx", "bybit", "gate"}, "registered exchanges")
    check(bingx_live["catalog_revision"] == entries["bingx"]["catalog_revision"]
          and bingx_live["transport"] == "gatewayd-unix-ipc", "BingX live evidence revision")
    check(set(bingx_live["records"]) == {row["id"] for row in bingx if row["status"] == "LIVE_VERIFIED"},
          "BingX live evidence coverage")
    for operation, row in bingx_live["records"].items():
        check(row["environment"] == ("demo" if operation.startswith("bingx.vst.") else "live"),
              "BingX evidence environment")
        check(row["http_status"] == 200 and row["exchange_code"] == "0"
              and row["delivery"] == "RESPONSE_RECEIVED" and row["raw_bytes"] > 0
              and row["schema_valid"] is True, "BingX live success envelope")
    for exchange, entry in entries.items():
        one = run(executable, "--check-catalog", root / exchange, "--catalog-exchange", exchange)
        check(one == {k: v for k, v in entry.items() if k != "exchange"}, "single/set inspection agreement")
    check(run(executable, "--check-catalog", root / "bitget")["documented_operations"] == count,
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
