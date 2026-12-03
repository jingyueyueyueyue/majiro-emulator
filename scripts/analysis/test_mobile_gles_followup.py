"""Run the production GLES integer oracle on a connected Android device."""
from pathlib import Path
import ast
import json
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from generate_portable_pixels import generate
from port_common import ROOT, timestamp, write_json


def run(serial):
    sdk = Path("D:/AndroidSDK-recovered")
    adb = sdk / "platform-tools/adb.exe"
    compiler = sdk / "ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
    folder = ROOT / "archive/2026-12/20261203_render_followup/mobile_gles"
    folder.mkdir(parents=True, exist_ok=True)
    generated = folder / "portable_pixels.cpp"
    generate(generated)
    binary = folder / "majiro_gles_followup"
    args = [str(compiler), "--target=aarch64-linux-android26", "-O3", "-std=c++20", "-static-libstdc++", "-ffp-contract=off",
            "-I" + str(ROOT / "player/core"), str(generated), str(ROOT / "scripts/analysis/gles_integer_oracle.cpp"),
            "-lEGL", "-lGLESv3", "-o", str(binary)]
    result = subprocess.run(args, capture_output=True, timeout=120, cwd=folder)
    (folder / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf8", "replace"))
    remote = "/data/local/tmp/majiro_gles_followup"
    base = [str(adb), "-s", serial]
    properties = {}
    for name in ("ro.product.model", "ro.product.manufacturer", "ro.soc.model", "ro.build.version.release"):
        properties[name] = subprocess.check_output(base + ["shell", "getprop", name], timeout=20).decode().strip()
    subprocess.run(base + ["push", str(binary), remote], check=True, capture_output=True, timeout=30)
    try:
        subprocess.run(base + ["shell", "chmod", "700", remote], check=True, capture_output=True, timeout=20)
        result = subprocess.run(base + ["shell", remote], capture_output=True, timeout=180)
        (folder / "20261203_run.txt").write_bytes(result.stdout + result.stderr)
        report = {"timestamp": timestamp(), "device_accessed": True, "device": properties,
                  "scope": "Connected Android native EGL Pbuffer GLES3 production shader and pixel oracle; no app installed or user game launched; not WindowSurface/SurfaceFlinger validation",
                  "exit_code": result.returncode}
        try:
            report["oracle"] = json.loads(result.stdout)
            report["status"] = "passed" if result.returncode == 0 else "failed"
        except ValueError:
            report["status"] = "failed"
            report["output"] = (result.stdout + result.stderr).decode("utf8", "replace")[-8000:]
        # Use exactly the same before/after program as the desktop benchmark.
        tree = ast.parse((ROOT / "scripts/analysis/test_render_followup.py").read_text(encoding="utf8"))
        checks = next(ast.literal_eval(node.value) for node in tree.body if isinstance(node, ast.Assign)
                      and any(isinstance(target, ast.Name) and target.id == "GL_CHECKS" for target in node.targets))
        glyph_source = folder / "20261203_mobile_glyph_batch.cpp"
        glyph_source.write_text(checks, encoding="utf8")
        (folder / "before_gles3.hpp").write_bytes((folder.parent / "before/player/core/gles3_integer_display.hpp").read_bytes())
        glyph_binary = folder / "majiro_glyph_followup"
        args = [str(compiler), "--target=aarch64-linux-android26", "-O3", "-std=c++20", "-static-libstdc++", "-ffp-contract=off",
                "-I" + str(folder), "-I" + str(ROOT / "player/core"), str(glyph_source), "-lEGL", "-lGLESv3", "-o", str(glyph_binary)]
        result = subprocess.run(args, capture_output=True, timeout=120, cwd=folder)
        (folder / "20261203_glyph_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(result.stderr.decode("utf8", "replace"))
        glyph_remote = "/data/local/tmp/majiro_glyph_followup"
        subprocess.run(base + ["push", str(glyph_binary), glyph_remote], check=True, capture_output=True, timeout=30)
        try:
            subprocess.run(base + ["shell", "chmod", "700", glyph_remote], check=True, capture_output=True, timeout=20)
            result = subprocess.run(base + ["shell", glyph_remote], capture_output=True, timeout=180)
            (folder / "20261203_glyph_run.txt").write_bytes(result.stdout + result.stderr)
            report["mobile_glyph_batch"] = json.loads(result.stdout)
            if result.returncode:
                report["status"] = "failed"
        finally:
            subprocess.run(base + ["shell", "rm", "-f", glyph_remote], capture_output=True, timeout=20)
            glyph_binary.unlink(missing_ok=True)
        write_json(ROOT / "reports/mobile_gles_followup_tests.json", report)
        write_json(folder / "20261203_report.json", report)
        print(json.dumps(report))
        return report
    finally:
        subprocess.run(base + ["shell", "rm", "-f", remote], capture_output=True, timeout=20)
        binary.unlink(missing_ok=True)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_mobile_gles_followup.py <adb-serial>")
    run(sys.argv[1])
