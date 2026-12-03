"""Compare the actual deferred producer before and after the render followup.

Texture IDs/bytes count immutable source allocations presented to a consumer;
they are upload demand, not a claim about Android driver timing. Pixel checks
compare complete RGBA vectors directly. No file or frame hashes are computed.
"""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("build", "convert")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from port_common import ROOT, timestamp, write_json


def available_modes(baseline):
    ready = all((baseline / name).is_file() for name in ("portable_pixels_wrapper.inc", "deferred_pixels.inc"))
    return ("before", "after") if ready else ("after",)


def run():
    folder = ROOT / "archive/2026-12/20261203_render_followup/deferred_benchmark"
    before = folder.parent / "deferred_before"
    folder.mkdir(parents=True, exist_ok=True)
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    report = {"timestamp": timestamp(), "device_accessed": False,
              "baseline_available": "before" in available_modes(before),
              "scope": "Production portable pixel producer, direct full RGBA comparisons; upload demand measured by unique immutable texture identities; Windows CPU producer timing, no GL, swap or device FPS"}
    modes = available_modes(before)
    for mode in modes:
        target = folder / mode
        target.mkdir(exist_ok=True)
        generated = target / "portable_pixels.cpp"
        generate(generated)
        text = generated.read_text(encoding="utf8")
        if mode == "before":
            old = (before / "portable_pixels_wrapper.inc").read_text(encoding="utf8")
            # The generator can consume an archived wrapper without modifying source.
            import generate_portable_pixels as generator
            native = (ROOT / "player/native/majiro_pixels.cpp").read_text(encoding="utf8")
            body = generator.section(native, "struct Page {", "static ComPtr<IWICImagingFactory> factory()")
            body = body[:body.index("static void checked(")] + body[body.index("static size_t used()") :]
            body = body.replace("static std::vector<std::wstring> private_fonts;\n", "")
            text = old.replace("/*PAGE_ALGORITHMS*/", body + "\n" + generator.section(native, "static void composite(", "static std::wstring save_path("))
            text = text.replace("/*BASIC_OPERATIONS*/", generator.section(native, '    if(op=="create")', '    if(op=="glyphs")'))
            text = text.replace("/*ADVANCED_OPERATIONS*/", generator.section(native, '    if(op=="modify")', 'extern "C" __declspec(dllexport) char* __cdecl RuriPixels('))
        generated.write_text(text, encoding="utf8")
        deferred = ((before if mode == "before" else ROOT / "player/core") / "deferred_pixels.inc").read_text(encoding="utf8")
        deferred = deferred.replace("void gpu_materialize(int page){", "uint64_t benchmark_materializations=0;\nvoid gpu_materialize(int page){")
        deferred = deferred.replace("auto replay=std::move(found->second.replay);", "++benchmark_materializations;auto replay=std::move(found->second.replay);")
        (target / "deferred_pixels.inc").write_text(deferred, encoding="utf8")
        binary = target / "probe.exe"
        args = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/utf-8", "/fp:strict", "/DNOMINMAX",
                "/I" + str(target), "/I" + str(ROOT / "player/core"), str(ROOT / "scripts/analysis/deferred_followup_probe.cpp"),
                "/Fo" + str(target) + os.sep, "/Fe" + str(binary)]
        result = subprocess.run(args, cwd=target, env=environment, capture_output=True, timeout=120)
        (target / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(result.stdout.decode("utf8", "replace"))
    samples = {mode: [] for mode in modes}
    # Alternating order balances background load and CPU power-state changes.
    for n in range(7):
        for mode in (modes if n % 2 == 0 else tuple(reversed(modes))):
            target = folder / mode
            binary = target / "probe.exe"
            result = subprocess.run([str(binary)], cwd=target, env=environment, capture_output=True, timeout=180)
            (target / f"20261203_run_{n}.json").write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(result.stderr.decode("utf8", "replace"))
            samples[mode].append(json.loads(result.stdout))
    for mode in modes:
        report[mode] = dict(samples[mode][0])
        report[mode]["producer_us_per_frame"] = sorted(x["producer_us_per_frame"] for x in samples[mode])[3]
        report[mode]["timing_samples"] = [x["producer_us_per_frame"] for x in samples[mode]]
        target = folder / mode
        for pattern in ("*.obj", "*.exe"):
            for path in target.glob(pattern):
                path.unlink()
    report["status"] = "passed" if report["after"]["mixed_mismatches"] == 0 and report["after"]["exact_cases"] == report["after"]["total_cases"] else "failed"
    write_json(ROOT / "reports/deferred_followup_tests.json", report)
    write_json(folder / "20261203_report.json", report)
    print(json.dumps(report))
    if report["status"] != "passed":
        raise RuntimeError("deferred followup regression")
    return report


if __name__ == "__main__":
    run()
