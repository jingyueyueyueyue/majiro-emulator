"""Compare every decoded operand with the independent Python MJO reader."""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("convert", "build")]
from port_common import ROOT, archive_dir, write_json
from majiro_mjo import Script, opcode_table


def digest(value):
    result = 14695981039346656037
    def byte(value):
        nonlocal result
        result = ((result ^ value) * 1099511628211) & ((1 << 64) - 1)
    def walk(value):
        if isinstance(value, (int, float)):
            byte(ord("n"))
            for part in struct.pack("<d", value): byte(part)
        elif isinstance(value, str):
            byte(ord("s"))
            for part in value.encode("utf-8"): byte(part)
            byte(0)
        else:
            byte(ord("["))
            for part in value: walk(part)
            byte(ord("]"))
    walk(value)
    return f"{result:016x}"


def build(evidence):
    work = evidence / "luajit"
    shutil.copytree(ROOT / "references/player/LuaJIT", work, ignore=shutil.ignore_patterns(".git"))
    environment = os.environ.copy()
    environment["PATH"] = r"C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + environment["PATH"]
    result = subprocess.run([r"C:\msys64\usr\bin\make.exe", "-j6", "BUILDMODE=static"],
                            cwd=work, env=environment, capture_output=True)
    (evidence / "host_luajit.log").write_bytes(result.stdout + result.stderr)
    if result.returncode: raise RuntimeError("host LuaJIT build failed")
    definitions = opcode_table()
    (evidence / "majiro_opcodes.hpp").write_text(
        '#pragma once\n#include <array>\n#include <cstdint>\nnamespace majiro {\n'
        'struct Opcode{uint16_t code;const char* encoding;};\n'
        f'inline constexpr std::array<Opcode,{len(definitions)}> kOpcodes={{{{\n' +
        ',\n'.join(f'{{{code},"{encoding}"}}' for code, (_, encoding) in sorted(definitions.items())) +
        '\n}};\n}\n', encoding="ascii")
    output = evidence / "compact_probe.exe"
    command = [r"C:\msys64\mingw64\bin\g++.exe", "-O2", "-std=c++20", "-static", "-o", str(output),
               "-I" + str(evidence), "-I" + str(ROOT / "player/core"), "-I" + str(work / "src"),
               str(ROOT / "scripts/analysis/compact_script_probe.cpp"), str(ROOT / "player/core/lua_script.cpp"),
               str(ROOT / "player/core/majiro_core.cpp"), str(work / "src/libluajit.a"), "-lwinmm"]
    result = subprocess.run(command, capture_output=True, env=environment)
    (evidence / "probe_build.log").write_bytes(result.stdout + result.stderr)
    if result.returncode: raise RuntimeError("compact probe compile failed: " + str(evidence))
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scripts", type=Path, nargs="+")
    args = parser.parse_args()
    evidence = archive_dir("compact_script_verification")
    probe = build(evidence)
    records = []
    for path in args.scripts:
        expected = Script(path.name, path.read_bytes()).runtime_data()["code"]
        record = json.loads(subprocess.check_output([str(probe), str(path)], text=True))
        assert record["rows"] == len(expected), path
        assert record["digest"] == digest(expected), path
        record["script"] = str(path);record["status"] = "passed";records.append(record)
    report = {"status": "passed", "scripts": records, "device_verified": False}
    write_json(evidence / "results.json", report)
    write_json(ROOT / "reports/compact_script_verification.json", report)
    print(json.dumps(report))


if __name__ == "__main__": main()
