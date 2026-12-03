"""Execute production deferred lists and shaders against the CPU pixel oracle."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from port_common import ROOT, sha256, timestamp, write_json
from gles_test_support import ANGLE, import_libraries, include_headers


def run():
    folder = ROOT / "archive/2026-12/20261203_performance_p0/gles_integer"
    folder.mkdir(parents=True, exist_ok=True)
    environment = msvc_environment()
    libraries = import_libraries(folder, environment)
    include = include_headers(folder)
    generated = folder / "portable_pixels.cpp"
    generate(generated)
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "gles_integer_oracle.exe"
    source = ROOT / "scripts/analysis/gles_integer_oracle.cpp"
    try:
        arguments = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8", "/fp:strict", "/DNOMINMAX",
                     "/I" + str(include), "/I" + str(ROOT / "player/core"), str(generated), str(source),
                     "/Fo" + str(folder) + os.sep, "/Fe" + str(binary), *map(str, libraries)]
        result = subprocess.run(arguments, cwd=folder, env=environment, capture_output=True, timeout=120)
        (folder / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("GLES oracle compile failed: " + result.stdout.decode("utf8", "replace"))
        environment["PATH"] = str(ANGLE) + os.pathsep + environment["PATH"]
        result = subprocess.run([str(binary)], cwd=folder, env=environment, capture_output=True, timeout=180)
        (folder / "20261203_run.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("GLES oracle failed: " + result.stderr.decode("utf8", "replace"))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False,
                      scope="Actual ANGLE GLES3 integer shader execution, byte comparisons against generated production CPU provider",
                      benchmark_scope="Windows RTX 5070 Ti ANGLE D3D11; median of 7 batches of 10 frames after 5 warmups; production command/list generation and CPU raster or GPU glFinish; no readback, device upload, final display pass, swap or VSync; CPU host consumes bytes without copying",
                      source_sha256={str(p.relative_to(ROOT)): sha256(p) for p in (source, ROOT / "player/core/gles3_integer_display.hpp", ROOT / "player/core/deferred_pixels.inc", ROOT / "player/core/display_list.hpp", ROOT / "player/core/screen_view.hpp", ROOT / "player/android/gles3_display.hpp")})
        write_json(ROOT / "reports/gles_integer_tests.json", report)
        write_json(folder / "20261203_report.json", report)
        print(json.dumps(report, ensure_ascii=False))
        return report
    finally:
        for extension in ("*.obj", "*.exe", "*.lib", "*.exp", "*.def"):
            for path in folder.glob(extension):
                path.unlink()
        shutil.rmtree(folder / "include", ignore_errors=True)


if __name__ == "__main__":
    run()
