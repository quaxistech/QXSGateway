#!/usr/bin/env python3
"""Регрессионная матрица текущего Gateway, включая каталог; не повторяет QXSLib acceptance."""
import argparse
import os
import pathlib
import shlex
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[1]
BASE_TESTS = {"gateway.dependencies", "gateway.domain", "gateway.application", "gateway.rate_limiter"}
FULL_TESTS = BASE_TESTS | {"gateway.config", "gateway.lifecycle", "gateway.schema", "gateway.catalog",
                           "gateway.source_contracts", "gateway.source_inventory", "gateway.multi_catalog",
                           "gateway.catalog_cli", "gateway.http_contract", "gateway.protocol_contract",
                           "gateway.quota_contract", "gateway.advanced_contract", "gateway.sbe_schema",
                           "gateway.http_engine", "gateway.http_pool", "gateway.ws_codec", "gateway.ws_engine", "gateway.ws_bingx", "gateway.ws_transport", "gateway.access", "gateway.command_journal", "gateway.secure_service", "gateway.stream_sdk"}


def run(command, log, env):
    print("$ " + shlex.join(command), flush=True)
    with log.open("w", encoding="utf-8") as output:
        output.write("$ " + shlex.join(command) + "\n")
        output.flush()
        with subprocess.Popen(command, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, errors="replace") as process:
            if process.stdout is None:
                raise RuntimeError("no process output")
            for line in process.stdout:
                print(line, end="", flush=True)
                output.write(line)
            if process.wait() != 0:
                raise RuntimeError(f"command failed; log: {log}")


def verify_report(path, expected):
    root = ET.parse(path).getroot()
    tests = root.findall(".//testcase")
    names = [case.attrib.get("name") for case in tests]
    if len(names) != len(expected) or set(names) != expected:
        raise RuntimeError(f"unexpected tests: {names}; expected {sorted(expected)}")
    for case in tests:
        if (case.find("failure") is not None or case.find("error") is not None or
                case.find("skipped") is not None or case.attrib.get("status", "run") != "run"):
            raise RuntimeError(f"test did not pass: {case.attrib.get('name')}")
    print(f"Verified {len(names)}/{len(expected)} test cases, no skipped tests", flush=True)
    return len(names)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--clean", action="store_true",
                        help="Clean each selected build before compiling (e.g. after restoring files)")
    parser.add_argument("--phase", choices=["all", "debug", "release", "asan", "tsan"], default="all")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    logs = ROOT / "build" / "gateway-checks"
    logs.mkdir(parents=True, exist_ok=True)
    phases = ["debug", "release", "asan", "tsan"] if args.phase == "all" else [args.phase]
    count = 0
    for phase in phases:
        env = os.environ.copy()
        if phase == "asan":
            env.update(ASAN_OPTIONS="detect_leaks=1:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        if phase == "tsan":
            env["TSAN_OPTIONS"] = "halt_on_error=1"
        run(["cmake", "--preset", phase], logs / f"{phase}-configure.log", env)
        build = ["cmake", "--build", "--preset", phase, "--parallel", str(args.jobs)]
        if args.clean:
            # Clean only the selected CMake build, not other research data,
            # source files or the separately checked out QXSLib repository.
            build.append("--clean-first")
        run(build, logs / f"{phase}-build.log", env)
        junit = logs / f"{phase}.xml"
        junit.unlink(missing_ok=True)
        run(["ctest", "--preset", phase, "--output-junit", str(junit)], logs / f"{phase}-test.log", env)
        count += verify_report(junit, BASE_TESTS if phase == "tsan" else FULL_TESTS)
    print(f"GATEWAY {'MATRIX' if args.phase == 'all' else args.phase.upper()} PASSED: {count} test cases; logs: {logs}")
    if "tsan" in phases:
        print("TSan scope: domain, resources, Runtime, shared rate limiter; JSON/Config, catalog, HTTP/WS execution/transport daemon launcher, secure access, command journal and IPC SDK excluded explicitly.")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, ET.ParseError) as error:
        print(f"GATEWAY FAILED: {error}", file=sys.stderr)
        sys.exit(1)
