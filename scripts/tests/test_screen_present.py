"""Verify exact opaque/zoom kernels and measure the original scalar algorithm."""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from port_common import ROOT, archive_dir, sha256, timestamp, write_json


def run():
    folder = archive_dir("screen_present")
    generated = folder / "portable_pixels.cpp"
    generate(generated)
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "screen_present_benchmark.exe"
    source = ROOT / "scripts/tests/screen_present_benchmark.cpp"
    command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8",
               "/I" + str(ROOT / "player/core"), str(generated), str(source),
               "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]
    try:
        result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
        (folder / "compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("screen kernel compilation failed: " + str(folder))
        result = subprocess.run([str(binary)], cwd=folder, capture_output=True, timeout=120)
        (folder / "run.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("screen kernel checks failed: " + result.stderr.decode("utf8", "replace"))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False,
                      generated_provider_sha256=sha256(generated),
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          source, ROOT / "player/core/screen_present.hpp", ROOT / "player/core/screen_view.hpp",
                          ROOT / "player/native/majiro_pixels.cpp")},
                      evidence=str(folder.relative_to(ROOT)),
                      scope="Windows x64 MSVC /O2; original scalar algorithms and current production kernels; zoom median of 9 warmed samples, opaque copy median of 29; 2400 randomized full RGBA comparisons plus production dispatch across 3 viewport profiles",
                      limits="Timing covers CPU zoom and opaque-copy kernels. Deferred GPU clients use counted callbacks in the border checks. Excludes MJO VM, SDL, GPU driver and VSync.")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/screen_present_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
        return report
    finally:
        for path in (*folder.glob("*.obj"), binary):
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    run()
