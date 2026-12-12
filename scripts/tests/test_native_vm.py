"""Compile actual native CompactCode execution with both pinned Lua runtimes."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("convert", "build")]
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from build_player_core import msvc_environment
from majiro_mjo import opcode_table


def run():
    folder = archive_dir("native_vm")
    inputs = [ROOT / path for path in ("player/core/lua_script.cpp", "player/core/lua_script.hpp",
        "player/core/native_vm.inc", "player/runtime/majiro_vm.lua", "player/runtime/player_boot.lua",
        "player/runtime/majiro_codec.lua",
        "scripts/tests/native_vm_probe.cpp", "scripts/tests/native_vm_checks.lua")]
    source_hashes = {str(path.relative_to(ROOT)): sha256(path) for path in inputs}
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    definitions = opcode_table()
    (folder / "majiro_opcodes.hpp").write_text(
        '#pragma once\n#include <array>\n#include <cstdint>\nnamespace majiro{\n'
        'struct Opcode{uint16_t code;const char* encoding;};\n'
        f'inline constexpr std::array<Opcode,{len(definitions)}> kOpcodes={{{{\n' +
        ',\n'.join(f'{{{code},"{encoding}"}}' for code, (_, encoding) in sorted(definitions.items())) +
        '\n}};}\n', encoding="ascii")

    def command(label, args, cwd=folder, timeout=120):
        result = subprocess.run(list(map(str, args)), cwd=cwd, env=env, capture_output=True, timeout=timeout)
        (folder / (label + ".log")).write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(label + " failed: " + str(folder / (label + ".log")))
        return result.stdout

    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "scope": "native C++ hot numeric instruction subset versus production Lua VM",
              "runtimes": {}, "evidence": str(folder.relative_to(ROOT))}
    try:
        for kind in ("lua51", "luajit21"):
            work = folder / kind
            work.mkdir()
            if kind == "lua51":
                include = ROOT / "references/player/lua/src"
                sources = sorted(path for path in include.glob("*.c") if path.name not in {"lua.c", "luac.c", "print.c"})
                command(kind + "_compile", [compiler, "/nologo", "/O2", "/MT", "/c", "/D_CRT_SECURE_NO_WARNINGS",
                                           "/Fo" + str(work) + os.sep, *sources], work)
                objects = list(work.glob("*.obj"))
            else:
                source = ROOT / "references/player/LuaJIT"
                shutil.copytree(source, work / "source", ignore=shutil.ignore_patterns(".git", "*.o", "*.obj", "*.a", "*.lib", "*.exe", "*.dll"))
                include = work / "source/src"
                command(kind + "_compile", ["cmd.exe", "/d", "/c", "msvcbuild.bat", "static"], include)
                objects = [include / "lua51.lib"]
            executable = work / "native_vm_probe.exe"
            command(kind + "_probe", [compiler, "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/fp:strict", "/utf-8",
                "/I" + str(folder), "/I" + str(ROOT / "player/core"), "/I" + str(include),
                "/Fo" + str(work) + os.sep, "/Fe" + str(executable),
                ROOT / "scripts/tests/native_vm_probe.cpp", ROOT / "player/core/lua_script.cpp",
                ROOT / "player/core/majiro_core.cpp", *objects], work)
            output = command(kind + "_run", [executable, ROOT, ROOT / "scripts/tests/native_vm_checks.lua"])
            report["runtimes"][kind] = json.loads(output)
    finally:
        # Build dependencies are disposable; retain only small source/log/evidence files.
        for kind in ("lua51", "luajit21"):
            path = folder / kind
            if path.exists():
                assert path.resolve().is_relative_to(folder.resolve()) and path.name in {"lua51", "luajit21"}
                shutil.rmtree(path)
    report["source_sha256"] = {str(path.relative_to(ROOT)): sha256(path) for path in inputs}
    assert report["source_sha256"] == source_hashes, "native VM inputs changed during verification"
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/native_vm.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return report


if __name__ == "__main__":
    run()
