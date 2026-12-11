"""Byte-compare scaled GPU modify with its disabled path on actual ANGLE GLES3."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert", "tests")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from gles_test_support import ANGLE, import_libraries, include_headers


def run():
    folder = archive_dir("gpu_scaled_modify")
    environment = msvc_environment()
    libraries = import_libraries(folder, environment)
    include = include_headers(folder)
    generated = folder / "portable_pixels.cpp"
    generate(generated)
    shutil.copy2(ROOT / "player/core/deferred_pixels.inc", folder / "deferred_pixels.inc")
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "gpu_scaled_modify_oracle.exe"
    source = ROOT / "scripts/tests/gpu_scaled_modify_oracle.cpp"
    try:
        arguments = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8", "/fp:strict", "/DNOMINMAX",
                     "/I" + str(folder), "/I" + str(include), "/I" + str(ROOT / "player/core"),
                     str(source), "/Fo" + str(folder) + os.sep, "/Fe" + str(binary), *map(str, libraries)]
        result = subprocess.run(arguments, cwd=folder, env=environment, capture_output=True, timeout=120)
        (folder / "compile.log").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("scaled modify GLES compilation failed: " + str(folder / "compile.log"))
        environment["PATH"] = str(ANGLE) + os.pathsep + environment["PATH"]
        result = subprocess.run([str(binary)], cwd=folder, env=environment, capture_output=True, timeout=180)
        (folder / "run.log").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError("scaled modify GLES oracle failed: " + result.stderr.decode("utf8", "replace"))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False,
                      scope="Actual ANGLE GLES3 integer shaders; every GPU case is compared byte-for-byte with the same generated provider after disabling scaled modify, precise barriers and deferred forwarding; raw destination RGBA is also compared",
                      generated_provider_sha256=sha256(generated),
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          source, ROOT / "player/core/deferred_pixels.inc", ROOT / "player/core/gles3_integer_display.hpp",
                          ROOT / "player/core/display_list.hpp", ROOT / "player/core/portable_pixels_wrapper.inc",
                          ROOT / "player/android/gles3_display.hpp")},
                      evidence=str(folder.relative_to(ROOT)),
                      limits="Desktop ANGLE only; no Android device, SUMIRE runtime tick, frame-rate or power measurement")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/gpu_scaled_modify_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
        return report
    finally:
        for extension in ("*.obj", "*.exe", "*.lib", "*.exp", "*.def"):
            for path in folder.glob(extension):
                path.unlink()
        shutil.rmtree(folder / "include", ignore_errors=True)


if __name__ == "__main__":
    run()
