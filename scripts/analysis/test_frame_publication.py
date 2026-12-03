"""Check production frame ownership and compare allocation/copy publication cost."""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from port_common import ROOT, sha256, timestamp, write_json


def run():
    folder = ROOT / "archive/2026-12/20261203_performance_p0/frame_publication"
    folder.mkdir(parents=True, exist_ok=True)
    generated = folder / "portable_pixels.cpp"
    generate(generated)
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "frame_publication_benchmark.exe"
    source = ROOT / "scripts/analysis/frame_publication_benchmark.cpp"
    command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8",
               "/I" + str(ROOT / "player/core"), str(generated), str(source),
               "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]
    try:
        result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
        (folder / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("frame publication compilation failed: " + str(folder))
        result = subprocess.run([str(binary)], cwd=folder, capture_output=True, timeout=120)
        (folder / "20261203_run.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("frame publication checks failed: " + result.stderr.decode("utf8", "replace"))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False,
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          source, ROOT / "player/core/frame_publication.hpp",
                          ROOT / "player/core/portable_pixels.hpp", ROOT / "player/core/portable_pixels_wrapper.inc",
                          ROOT / "player/native/majiro_pixels.cpp")},
                      scope="Windows x64 MSVC /O2; median of 9 measurements of 200 publications; baseline is original value capture+move; production generated pixel provider and owner queue checked",
                      limits="Publication microbenchmark excludes raster work, SDL upload and VSync; retained screen_view uses recycled copying; disposable scratch uses ownership transfer")
        write_json(folder / "20261203_report.json", report)
        write_json(ROOT / "reports/frame_publication_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
        return report
    finally:
        for path in (*folder.glob("*.obj"), binary):
            if path.exists():
                path.unlink()


if __name__ == "__main__":
    run()
