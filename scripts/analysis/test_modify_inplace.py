"""Byte-compare and benchmark identity and axis-aligned modify fast paths."""
from pathlib import Path
import ctypes
import hashlib
import json
import math
import os
import random
import statistics
import subprocess
import sys
import time

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert", "analysis")]
from benchmark_composition import Provider
from build_player_core import msvc_environment
import generate_portable_pixels
from port_common import ROOT, archive_dir, sha256, timestamp, write_json

MARKER = 'if(inplace_identity)return "OK";'
AXIS_MARKER = "const bool axis_aligned=angle==0;"


def instrument_gpu(folder, source, reference):
    deferred = (ROOT / "player/core/deferred_pixels.inc").read_text(encoding="utf8")
    if reference:
        if deferred.count(MARKER) != 1:
            raise RuntimeError("GPU identity modify marker missing or ambiguous")
        deferred = deferred.replace(MARKER, 'if(false)return "OK";')
    anchor = "void gpu_materialize(int page){"
    found = "auto found=gpu_pages.find(page);if(found==gpu_pages.end())return;"
    if deferred.count(anchor) != 1 or deferred.count(found) != 1:
        raise RuntimeError("GPU materialization instrumentation anchors changed")
    deferred = deferred.replace(anchor, "uint64_t benchmark_materializations=0;\n" + anchor)
    deferred = deferred.replace(found, found + "++benchmark_materializations;")
    (folder / "deferred_pixels.inc").write_text(deferred, encoding="utf8")
    with source.open("a", encoding="utf8") as stream:
        stream.write('''
extern "C" __declspec(dllexport) void bench_display_lists(int enabled) {
    majiro::pixels::display_lists(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_flush() { majiro::pixels::gpu_flush(); }
extern "C" __declspec(dllexport) uint64_t bench_materializations() {
    return majiro::pixels::benchmark_materializations;
}
''')


def gpu_functions(api):
    api.api.bench_display_lists.argtypes = [ctypes.c_int]
    api.api.bench_display_lists.restype = None
    api.api.bench_flush.argtypes = []
    api.api.bench_flush.restype = None
    api.api.bench_materializations.argtypes = []
    api.api.bench_materializations.restype = ctypes.c_uint64
    api.api.bench_display_lists(1)


def materializations(api):
    return int(api.api.bench_materializations())


def build(folder, source, environment):
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / (folder.name + ".dll")
    command = [str(compiler), "/nologo", "/LD", "/O2", "/EHsc", "/std:c++20", "/MT",
               "/I" + str(folder), "/I" + str(ROOT / "player/core"), str(source),
               str(ROOT / "scripts/analysis/composition_bench_host.cpp"), "/Fe:" + str(binary)]
    result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
    (folder / "compile.log").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError("modify benchmark compilation failed: " + str(folder))
    return Provider(binary)


def pixels(api, width, height, mask=False, handle=None):
    handle = handle or (2 if mask else 1)
    values = []
    for y in range(height):
        for x in range(width):
            reply = api(f"pixel {handle} {x} {y}")
            values.extend(int(value) for value in reply.split()[1:])
    return hashlib.sha256(bytes(values)).hexdigest()


def setup(api, width, height, rgba, mask=False):
    api("reset")
    api.api.bench_input(width, height, rgba)
    api("load 1 1 bench")
    if mask:
        api(f"create 2 {width} {height} 0 8")
        for index in range(width * height):
            api(f"set 2 {index % width} {index // width} {(index * 37 + 11) & 255}")
        api("antidata 1 2")


def setup_pair(api, width, height, source, destination, masked=False, alpha=True):
    api("reset")
    api.api.bench_input(width, height, source)
    api(f"load 1 {1 if alpha else 0} bench")
    api.api.bench_input(width, height, destination)
    api(f"load 2 {1 if alpha else 0} bench")
    if masked:
        for handle, bias in ((3, 11), (4, 29)):
            api(f"create {handle} {width} {height} 0 8")
            for index in range(width * height):
                api(f"set {handle} {index % width} {index // width} {(index * 37 + bias) & 255}")
        api("antidata 1 3")
        api("antidata 2 4")


def compare_axis_cases(reference, current):
    rng = random.Random(15620261024)
    for test in range(240):
        width, height = 1 + rng.randrange(35), 1 + rng.randrange(23)
        source, destination = rng.randbytes(width * height * 4), rng.randbytes(width * height * 4)
        masked = test % 4 == 0
        for api in (reference, current):
            setup_pair(api, width, height, source, destination, masked)
        sx, sy = rng.randrange(-2, width + 1), rng.randrange(-2, height + 1)
        sw, sh = rng.randrange(1, width + 3), rng.randrange(1, height + 3)
        dx, dy = rng.randrange(-2, width + 1), rng.randrange(-2, height + 1)
        dw, dh = rng.randrange(1, width + 4), rng.randrange(1, height + 4)
        xs, ys = dw / sw, dh / sh
        if test % 17 == 0:
            xs = -xs
        if test % 19 == 0:
            ys = -ys
        request = f"modify 1 {sx} {sy} {sw} {sh} 2 {dx} {dy} {dw} {dh} 0 {xs!r} {ys!r}"
        assert reference(request) == current(request) == "OK", (test, request)
        mode, anti = test % 5, (-1, 0, 1, 63, 127, 254)[test % 6]
        for api in (reference, current):
            assert api(f"drawmode 1 {mode}") == "OK"
        paste = f"paste 2 1 {sx} {sy} {sw} {sh} {(dx + dw / 2)!r} {(dy + dh / 2)!r} {xs!r} {ys!r} 0 {anti} 1"
        assert reference(paste) == current(paste) == "OK", (test, paste)
        assert pixels(reference, width, height, handle=2) == pixels(current, width, height, handle=2), test
        if masked:
            assert pixels(reference, width, height, handle=4) == pixels(current, width, height, handle=4), (test, "mask")
            for api in (reference, current):
                assert api("antidata 2 0") == "OK"
            assert pixels(reference, width, height, handle=2) == pixels(current, width, height, handle=2), (test, "raw alpha")
    return 240


def sumire_affine_benchmark(reference, current, rounds=60):
    width, height = 1024, 576
    requests = (
        ("enlarge_crop", "0x000001b6",
         f"modify 1 4 3 1016 570 2 0 0 1024 576 0 {1024 / 1016:.9g} {576 / 570:.9g}"),
        ("reduce_full", "0x000003b2",
         f"modify 1 0 0 1024 576 2 4 3 1016 570 0 {1016 / 1024:.9g} {570 / 576:.9g}"),
    )
    rows = []
    for shape, offset, request in requests:
        source = random.Random(10240576).randbytes(width * height * 4)
        destination = random.Random(57601024).randbytes(width * height * 4)
        for api in (reference, current):
            setup_pair(api, width, height, source, destination, alpha=False)
        for _ in range(5):
            assert reference(request) == current(request) == "OK"
        samples = {"before": [], "after": []}
        for iteration in range(rounds):
            order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
            for label, api in order:
                began = time.perf_counter_ns()
                assert api(request) == "OK"
                samples[label].append(time.perf_counter_ns() - began)
        hashes = []
        for api in (reference, current):
            assert api("presentview 2 0 0 0 screen").startswith("OK")
            hashes.append(api.frame_hash(width, height))
        assert hashes[0] == hashes[1]
        row = {label: summarize(values) for label, values in samples.items()}
        before, after = row["before"]["median_ms"], row["after"]["median_ms"]
        row.update(shape=shape, script_offset=offset, width=width, height=height, rounds=rounds,
                   median_speedup=round(before / after, 3) if after else None,
                   median_reduction_percent=round((before - after) * 100 / before, 2),
                   frame_sha256=hashes[0], request=request)
        rows.append(row)
    return rows


def compare_cases(reference, current):
    rng = random.Random(1562026)
    cases = 0
    for test in range(360):
        width, height = 1 + rng.randrange(17), 1 + rng.randrange(13)
        rgba = rng.randbytes(width * height * 4)
        masked = test % 5 == 0
        for api in (reference, current):
            setup(api, width, height, rgba, masked)
        fast = test % 3 != 0
        sx = rng.randrange(-2, width + 2)
        sy = rng.randrange(-2, height + 2)
        sw = rng.randrange(0, width + 4)
        sh = rng.randrange(0, height + 4)
        dx, dy, dw, dh = sx, sy, sw, sh
        xs = ys = 1
        angle = (0, 360, -360, 720)[test % 4]
        if not fast:
            dx += (1, -1, 0)[test % 3]
            dw = max(0, dw + 1)
            xs = (1, 1.5, 2)[test % 3]
            angle = 13 if test % 2 else angle
        request = f"modify 1 {sx} {sy} {sw} {sh} 1 {dx} {dy} {dw} {dh} {angle} {xs} {ys}"
        before = [pixels(api, width, height) for api in (reference, current)]
        assert before[0] == before[1]
        assert reference(request) == current(request) == "OK"
        after = [pixels(api, width, height) for api in (reference, current)]
        assert after[0] == after[1], (test, request)
        if masked:
            masks = [pixels(api, width, height, True) for api in (reference, current)]
            assert masks[0] == masks[1], (test, request, "mask")
        if fast and not masked:
            assert before[0] == after[0], (test, request, "identity changed pixels")
        cases += 1
    return cases


def summarize(samples):
    return {"median_ms": round(statistics.median(samples) / 1e6, 6),
            "p95_ms": round(sorted(samples)[math.ceil(len(samples) * .95) - 1] / 1e6, 6),
            "min_ms": round(min(samples) / 1e6, 6),
            "max_ms": round(max(samples) / 1e6, 6)}


def benchmark(reference, current, rounds=120):
    width, height = 1024, 576
    rgba = random.Random(10240576).randbytes(width * height * 4)
    for api in (reference, current):
        setup(api, width, height, rgba)
    request = f"modify 1 0 0 {width} {height} 1 0 0 {width} {height} 0 1 1"
    expected = pixels(reference, width, height)
    assert pixels(current, width, height) == expected
    for _ in range(6):
        assert reference(request) == current(request) == "OK"
    samples = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            began = time.perf_counter_ns()
            assert api(request) == "OK"
            samples[label].append(time.perf_counter_ns() - began)
    assert pixels(reference, width, height) == pixels(current, width, height) == expected
    result = {label: summarize(values) for label, values in samples.items()}
    before = result["before"]["median_ms"]
    after = result["after"]["median_ms"]
    result.update(width=width, height=height, rounds=rounds,
                  median_speedup=round(before / after, 3) if after else None,
                  median_reduction_percent=round((before - after) * 100 / before, 2),
                  avoided_snapshot_bytes_per_call=width * height * 4,
                  frame_sha256=expected)
    return result


def gpu_benchmark(reference, current, rounds=60):
    width, height = 1024, 576
    rgba = random.Random(5761024).randbytes(width * height * 4)
    for api in (reference, current):
        gpu_functions(api)
        setup(api, width, height, rgba)
    request = f"modify 1 0 0 {width} {height} 1 0 0 {width} {height} 0 1 1"

    def prepare(api, iteration):
        api.api.bench_flush()
        reply = api(f"extfill 1 3 5 67 39 {iteration * 1055123 & 0xffffff} 0")
        assert reply == "OK"
        return materializations(api)

    def flush_hash(api):
        api.api.bench_flush()
        assert api("presentview 1 0 0 0 screen").startswith("OK")
        return api.frame_hash(width, height)

    for iteration in range(6):
        for api in (reference, current):
            ready = prepare(api, iteration)
            assert api(request) == "OK"
            assert materializations(api) - ready == (1 if api is reference else 0)
    assert flush_hash(reference) == flush_hash(current)
    samples = {"before": [], "after": []}
    counts = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            ready = prepare(api, iteration + 6)
            began = time.perf_counter_ns()
            assert api(request) == "OK"
            samples[label].append(time.perf_counter_ns() - began)
            counts[label].append(materializations(api) - ready)
    assert counts["before"] == [1] * rounds
    assert counts["after"] == [0] * rounds
    expected = flush_hash(reference)
    assert flush_hash(current) == expected
    result = {label: summarize(values) for label, values in samples.items()}
    before = result["before"]["median_ms"]
    after = result["after"]["median_ms"]
    result.update(width=width, height=height, rounds=rounds,
                  median_speedup=round(before / after, 3) if after else None,
                  median_reduction_percent=round((before - after) * 100 / before, 2),
                  materializations_per_call_before=statistics.mean(counts["before"]),
                  materializations_per_call_after=statistics.mean(counts["after"]),
                  frame_sha256=expected)
    return result


def gpu_cases(reference, current):
    width, height = 19, 13
    rgba = random.Random(360013).randbytes(width * height * 4)
    for api in (reference, current):
        gpu_functions(api)
        setup(api, width, height, rgba)
    for test in range(24):
        for api in (reference, current):
            api.api.bench_flush()
            assert api(f"extfill 1 1 2 9 7 {test * 197209 & 0xffffff} 0") == "OK"
        dx = 0 if test % 2 == 0 else 1
        request = f"modify 1 0 0 {width} {height} 1 {dx} 0 {width} {height} 0 1 1"
        ready = [materializations(api) for api in (reference, current)]
        assert reference(request) == current(request) == "OK"
        deltas = [materializations(api) - before for api, before in zip((reference, current), ready, strict=True)]
        expected = 1 if dx else 0
        assert deltas[0] == 1 and deltas[1] == expected, (test, deltas)
        reference.api.bench_flush()
        current.api.bench_flush()
        assert pixels(reference, width, height) == pixels(current, width, height), test
    return 24


def run():
    folder = archive_dir("modify_inplace")
    environment = msvc_environment()
    current_folder, reference_folder = folder / "current", folder / "reference"
    current_folder.mkdir(), reference_folder.mkdir()
    current_source = current_folder / "portable_pixels.cpp"
    generate_portable_pixels.generate(current_source)
    generated = current_source.read_text(encoding="utf8")
    if generated.count(MARKER) != 1 or generated.count(AXIS_MARKER) != 1:
        raise RuntimeError("modify fast-path markers missing or ambiguous")
    reference = generated.replace(MARKER, 'if(false)return "OK";').replace(
        AXIS_MARKER, "const bool axis_aligned=false;")
    reference_source = reference_folder / "portable_pixels.cpp"
    reference_source.write_text(reference, encoding="utf8")
    instrument_gpu(current_folder, current_source, False)
    instrument_gpu(reference_folder, reference_source, True)
    report = {"status": "running", "timestamp": timestamp(), "device_accessed": False,
              "evidence": str(folder.relative_to(ROOT)),
              "reference": "Current generated provider with only the CPU/GPU identity and axis-aligned early paths disabled",
              "scope": "Windows x64 MSVC /O2 generated Android pixel provider and deferred display-list producer; command ABI included; no GL/SAF/device timing"}
    providers = []
    try:
        reference = build(reference_folder, reference_source, environment)
        providers.append(reference)
        current = build(current_folder, current_source, environment)
        providers.append(current)
        report["functional_cases"] = compare_cases(reference, current)
        report["axis_functional_cases"] = compare_axis_cases(reference, current)
        report["benchmark"] = benchmark(reference, current)
        report["sumire_affine_benchmark"] = sumire_affine_benchmark(reference, current)
        report["gpu_functional_cases"] = gpu_cases(reference, current)
        report["gpu_benchmark"] = gpu_benchmark(reference, current)
        report.update(status="passed", current_provider_sha256=sha256(current_source),
                      reference_provider_sha256=sha256(reference_source),
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          ROOT / "player/native/majiro_pixels.cpp",
                          ROOT / "player/core/deferred_pixels.inc",
                          ROOT / "scripts/analysis/composition_bench_host.cpp")},
                      limits="No Android device connected; no end-to-end SUMIRE tick or FPS claim")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/modify_inplace_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
    finally:
        for provider in providers:
            handle = provider.api._handle
            provider.api = None
            free = ctypes.windll.kernel32.FreeLibrary
            free.argtypes, free.restype = [ctypes.c_void_p], ctypes.c_int
            if not free(ctypes.c_void_p(handle)):
                raise OSError("failed to unload modify benchmark provider")
        for path in folder.rglob("*"):
            if path.is_file() and path.suffix.lower() in {".dll", ".obj", ".lib", ".exp", ".pdb", ".ilk"}:
                path.unlink()


if __name__ == "__main__":
    run()
