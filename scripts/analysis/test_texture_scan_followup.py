"""Measure exact TextureCache scanning/upload work without GPU runs or hashes."""
from pathlib import Path
import json
import os
import statistics
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, timestamp, write_json
from dependency_restore_render_test import FAKE_SDL
from test_texture_regions import CHECKS


def available_variants(baseline, current):
    return ([("before", baseline)] if baseline.is_file() else []) + [("after", current)]


def main():
    folder = ROOT / "archive/2026-12/20261203_render_followup/texture_scan"
    folder.mkdir(parents=True, exist_ok=True)
    include = folder / "include/SDL3"
    include.mkdir(parents=True, exist_ok=True)
    (include / "SDL.h").write_text(FAKE_SDL, encoding="ascii")
    source = folder / "scan.cpp"
    checks = CHECKS.replace('const auto hash=checksum(cache.get()->pixels);', '')
    checks = checks.replace('<<",\\\"rgba_fnv1a64\\\":\\\""<<std::hex<<hash<<std::dec<<"\\\",\\\"microseconds\\\":["', '<<",\\\"microseconds\\\":["')
    source.write_text(checks, encoding="ascii")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    versions = available_variants(folder.parent / "before/player/android/render_recovery.hpp", ROOT / "player/android/render_recovery.hpp")
    rows, binaries = {}, []
    try:
        for label, header in versions:
            binary = folder / (label + ".exe")
            binaries.append(binary)
            command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/DNOMINMAX", "/fp:strict",
                "/I" + str(folder / "include"), "/I" + str(header.parent), "/I" + str(ROOT / "player/android"),
                str(source), "/Fo" + str(folder / (label + ".obj")), "/Fe" + str(binary)]
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=90)
            (folder / (label + "_compile.log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(label + " compile: " + str(folder / (label + "_compile.log")))
        labels = tuple(label for label, _ in versions)
        samples = {label: [] for label in labels}
        for repeat in range(3):
            for label in (labels if repeat % 2 == 0 else tuple(reversed(labels))):
                result = subprocess.run([str(folder / (label + ".exe"))], cwd=folder, env=environment,
                    capture_output=True, timeout=90)
                (folder / (label + "_run_" + str(repeat) + ".log")).write_bytes(result.stdout + result.stderr)
                if result.returncode:
                    raise RuntimeError(label + " run: " + result.stderr.decode("utf8", "replace"))
                samples[label].append(json.loads(result.stdout))
        comparisons = []
        for i in range(5 if "before" in samples else 0):
            old, new = samples["before"][0]["cases"][i], samples["after"][0]["cases"][i]
            before_us = statistics.median(t for run in samples["before"] for t in run["cases"][i]["microseconds"])
            after_us = statistics.median(t for run in samples["after"] for t in run["cases"][i]["microseconds"])
            comparisons.append({"case": old["case"], "before_us": before_us, "after_us": after_us,
                "time_reduction_pct": 100 * (1 - after_us / before_us),
                "before_bytes": old["upload_bytes"], "after_bytes": new["upload_bytes"],
                "before_calls": old["update_calls"], "after_calls": new["update_calls"]})
        report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
            "baseline_available": "before" in samples, "after": samples["after"][0],
            "scope": "same 1280x720 RGBA inputs, actual production scan and exact SDL upload copies; three alternating runs of seven samples x80 updates; 200 random batched changes per run",
            "evidence": str(folder.relative_to(ROOT)), "comparisons": comparisons}
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/texture_scan_followup_tests.json", report)
        print(json.dumps(report))
    finally:
        for path in (*folder.glob("*.obj"), *binaries):
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
