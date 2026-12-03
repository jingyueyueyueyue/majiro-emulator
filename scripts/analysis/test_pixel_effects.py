"""Compare integer SIMD effects to scalar kernels and the pre-change provider."""
from pathlib import Path
import json
import os
import subprocess
import sys
sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert")]
from build_player_core import msvc_environment
import generate_portable_pixels
from port_common import ROOT, archive_dir, sha256, timestamp, write_json


def run():
    folder = archive_dir("pixel_effects")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    source = ROOT / "scripts/analysis/pixel_effects_benchmark.cpp"
    previous = ROOT / "archive/2026-12/20261203_performance_p0/before_effects"
    results = {}
    try:
        for label in (("baseline", "current") if previous.is_dir() else ("current",)):
            generated = folder / (label + ".cpp")
            generate_portable_pixels.ROOT = previous if label == "baseline" else ROOT
            generate_portable_pixels.generate(generated)
            binary = folder / (label + ".exe")
            command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8",
                       "/I" + str(ROOT / "player/core"), str(generated), str(source),
                       "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
            (folder / (label + "_compile.txt")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError("effects compilation failed: " + str(folder))
            result = subprocess.run([str(binary), label], cwd=folder, capture_output=True, timeout=120)
            (folder / (label + "_run.txt")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError("effects validation failed: " + result.stderr.decode("utf8", "replace"))
            results[label] = json.loads(result.stdout)
        report = results["current"]
        if "baseline" in results:
            assert results["baseline"]["production_hashes"] == report["production_hashes"], "production effect bytes changed"
        report.update(timestamp=timestamp(), device_accessed=False, evidence=str(folder.relative_to(ROOT)),
                      before_provider_compared="baseline" in results,
                      generated_provider_sha256=sha256(folder / "current.cpp"),
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          source, ROOT / "player/core/pixel_effects.hpp", ROOT / "player/native/majiro_pixels.cpp")},
                      scope="Windows x64 MSVC /O2; 5000 randomized scalar/SIMD RGBA comparisons, 480 production checkpoint hashes with clipping/self-alias/masks, median of 9 warmed CPU kernel samples",
                      limits="No Android device; no GPU or end-to-end frame rate measurement")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/pixel_effects_tests.json", report)
        print(json.dumps({key: value for key, value in report.items() if key != "production_hashes"}))
        return report
    finally:
        generate_portable_pixels.ROOT = ROOT
        for pattern in ("*.obj", "*.exe"):
            for path in folder.glob(pattern):
                path.unlink()


if __name__ == "__main__":
    run()
