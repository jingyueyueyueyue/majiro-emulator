"""Fuzz precise deferred barriers against global replay on one generated provider."""
from pathlib import Path
import ctypes
import json
import os
import random
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert", "tests")]
from benchmark_composition import Provider
from build_player_core import msvc_environment
import generate_portable_pixels
from port_common import ROOT, archive_dir, sha256, timestamp, write_json


EXPORTS = r'''
extern "C" __declspec(dllexport) void bench_display_lists(int enabled) {
    majiro::pixels::display_lists(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_precision(int enabled) {
    majiro::pixels::gpu_precision_barrier(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_scaled_modify(int enabled) {
    majiro::pixels::gpu_scaled_modify(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_forward(int enabled) {
    majiro::pixels::gpu_deferred_forward(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_reset_counters() {
    majiro::pixels::gpu_materializations=0;majiro::pixels::gpu_cpu_barriers=0;
    majiro::pixels::gpu_cpu_replayed_pages=0;majiro::pixels::gpu_last_replay_pages=0;
    majiro::pixels::gpu_replay_serial=0;majiro::pixels::gpu_dependency_queries=0;
    majiro::pixels::gpu_dependency_candidates=0;majiro::pixels::gpu_dependency_full_scans=0;
    majiro::pixels::gpu_scaled_modify_draws=0;majiro::pixels::gpu_deferred_source_forwards=0;
    majiro::pixels::gpu_replay_page_history.fill(0);
}
extern "C" __declspec(dllexport) int bench_snapshot_lifetime(int id) {
    using namespace majiro::pixels;
    auto original=gpu_texture(id);
    const auto weak=std::weak_ptr<const std::vector<uint8_t>>(original.rgba);
    gpu_clear_sources();
    auto reused=gpu_texture(id);
    if(reused.rgba!=original.rgba)return 0;
    gpu_clear_sources();
    original.rgba.reset();reused.rgba.reset();
    return weak.expired()?1:0;
}
extern "C" __declspec(dllexport) uint64_t bench_pending() { return majiro::pixels::gpu_pages.size(); }
extern "C" __declspec(dllexport) uint64_t bench_materializations() { return majiro::pixels::gpu_materializations; }
extern "C" __declspec(dllexport) uint64_t bench_cpu_barriers() { return majiro::pixels::gpu_cpu_barriers; }
extern "C" __declspec(dllexport) uint64_t bench_last_replay() { return majiro::pixels::gpu_last_replay_pages; }
extern "C" __declspec(dllexport) uint64_t bench_total_replay() { return majiro::pixels::gpu_cpu_replayed_pages; }
extern "C" __declspec(dllexport) uint64_t bench_replay_serial() { return majiro::pixels::gpu_replay_serial; }
extern "C" __declspec(dllexport) uint64_t bench_replay_at(uint64_t serial) { return majiro::pixels::gpu_replay_pages_at(serial); }
extern "C" __declspec(dllexport) uint64_t bench_dependency_queries() { return majiro::pixels::gpu_dependency_queries; }
extern "C" __declspec(dllexport) uint64_t bench_dependency_candidates() { return majiro::pixels::gpu_dependency_candidates; }
extern "C" __declspec(dllexport) uint64_t bench_full_scans() { return majiro::pixels::gpu_dependency_full_scans; }
extern "C" __declspec(dllexport) uint64_t bench_scaled_draws() { return majiro::pixels::gpu_scaled_modify_draws; }
extern "C" __declspec(dllexport) uint64_t bench_forwards() { return majiro::pixels::gpu_deferred_source_forwards; }
extern "C" __declspec(dllexport) size_t bench_page_size(int page) {
    majiro::pixels::gpu_materialize(page);return majiro::pixels::get(page).rgba.size();
}
extern "C" __declspec(dllexport) const uint8_t* bench_page_data(int page) {
    return majiro::pixels::get(page).rgba.data();
}
extern "C" __declspec(dllexport) const char* bench_page_meta(int page) {
    static std::string result;const auto& p=majiro::pixels::get(page);
    std::ostringstream out;out<<p.w<<' '<<p.h<<' '<<p.depth<<' '<<p.alpha<<' '<<p.drawmode<<' '<<p.antidata;
    result=out.str();return result.c_str();
}
'''


def build(folder, source, environment):
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / (folder.name + ".dll")
    arguments = [str(compiler), "/nologo", "/LD", "/O2", "/EHsc", "/std:c++20", "/MT",
                 "/utf-8", "/fp:strict", "/DNOMINMAX", "/I" + str(folder),
                 "/I" + str(ROOT / "player/core"), str(source),
                 str(ROOT / "scripts/tests/composition_bench_host.cpp"), "/Fe:" + str(binary)]
    result = subprocess.run(arguments, cwd=folder, env=environment, capture_output=True, timeout=120)
    (folder / "compile.log").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError("precision barrier provider compilation failed: " + str(folder / "compile.log"))
    return Provider(binary)


def configure(api, precise, scaled=True, forward=True):
    api.api.bench_precision.argtypes = [ctypes.c_int]
    api.api.bench_scaled_modify.argtypes = [ctypes.c_int]
    api.api.bench_forward.argtypes = [ctypes.c_int]
    api.api.bench_display_lists.argtypes = [ctypes.c_int]
    api.api.bench_display_lists(1)
    api.api.bench_precision(int(precise))
    api.api.bench_scaled_modify(int(scaled))
    api.api.bench_forward(int(forward))
    for name in ("bench_pending", "bench_materializations", "bench_cpu_barriers", "bench_last_replay",
                 "bench_total_replay", "bench_replay_serial", "bench_dependency_queries",
                 "bench_dependency_candidates", "bench_full_scans", "bench_scaled_draws", "bench_forwards"):
        getattr(api.api, name).restype = ctypes.c_uint64
    api.api.bench_replay_at.argtypes = [ctypes.c_uint64]
    api.api.bench_replay_at.restype = ctypes.c_uint64
    api.api.bench_page_size.argtypes = [ctypes.c_int]
    api.api.bench_page_size.restype = ctypes.c_size_t
    api.api.bench_page_data.argtypes = [ctypes.c_int]
    api.api.bench_page_data.restype = ctypes.c_void_p
    api.api.bench_page_meta.argtypes = [ctypes.c_int]
    api.api.bench_page_meta.restype = ctypes.c_char_p


def counter(api, name):
    return int(getattr(api.api, name)())


def counters(api):
    names = ("pending", "materializations", "cpu_barriers", "last_replay", "total_replay",
             "replay_serial", "dependency_queries", "dependency_candidates", "full_scans",
             "scaled_draws", "forwards")
    return {name: counter(api, "bench_" + name) for name in names}


def page(api, handle):
    size = api.api.bench_page_size(handle)
    data = api.api.bench_page_data(handle)
    return ctypes.string_at(data, size), api.api.bench_page_meta(handle).decode()


def pages(api, handles=range(1, 7)):
    return {handle: page(api, handle) for handle in handles}


def page_difference(expected, actual):
    for handle in expected:
        left, right = expected[handle][0], actual[handle][0]
        if left != right:
            at = next((n for n, (a, b) in enumerate(zip(left, right)) if a != b), min(len(left), len(right)))
            return {"page": handle, "byte": at, "expected": left[at:at + 16].hex(),
                    "actual": right[at:at + 16].hex(), "expected_meta": expected[handle][1],
                    "actual_meta": actual[handle][1]}
    return {"metadata_mismatch": True}


def setup_pages(api, width=17, height=13):
    api("reset")
    for handle in range(1, 5):
        api(f"create {handle} {width} {height} 0")
    for handle in range(5, 7):
        api(f"create {handle} {width} {height} 0 8")


def directed_barrier(reference, current):
    for api in (reference, current):
        setup_pages(api, 24, 16)
        api("fill 1 0 0 24 16 324508639")
        api("extcopy 1 0 0 12 12 2 0 0 1")
        api("fill 3 0 0 24 16 172819")
        api("fill 4 0 0 24 16 591751")
        api.api.bench_reset_counters()
        assert api("set 1 0 0 1162165201") == "OK"
    precise = counters(current)
    global_replay = counters(reference)
    assert precise["last_replay"] == 1, precise
    assert global_replay["last_replay"] == 3, global_replay
    assert precise["pending"] == 2 and global_replay["pending"] == 0
    assert precise["full_scans"] == 0 and precise["dependency_candidates"] == 1
    assert global_replay["full_scans"] == 1
    serial = precise["replay_serial"]
    assert serial == 1 and current.api.bench_replay_at(serial - 1) == 1
    assert pages(reference) == pages(current)
    return {"precise": precise, "global": global_replay}


def deferred_forward(reference, current):
    for api in (reference, current):
        setup_pages(api, 20, 14)
        api("fill 1 0 0 20 14 269488144")
        api("extfill 1 2 1 15 10 8421631 113")
        api("copy 1 0 0 20 14 2 0 0")
        api("fill 3 0 0 20 14 13421772")
        api.api.bench_reset_counters()
        assert api("copy 2 1 2 15 10 3 3 2") == "OK"
    assert counter(current, "bench_forwards") == 1
    assert counter(reference, "bench_forwards") == 0
    assert counter(current, "bench_materializations") == 0
    assert counter(reference, "bench_materializations") == 1
    current_counts, fallback_counts = counters(current), counters(reference)
    assert pages(reference) == pages(current)
    return {"current": current_counts, "fallback": fallback_counts}


def saved_point_uses_deferred_pixels(api):
    setup_pages(api, 24, 16)
    assert api.api.bench_snapshot_lifetime(1) == 1
    api("fill 1 0 0 24 16 324508639")
    api("copy 1 0 0 24 16 2 0 0")
    assert counter(api, "bench_pending") > 0
    assert api("checkpoint_capture") == "OK"
    assert counter(api, "bench_pending") > 0
    assert api("checkpoint_compare_saved") == "OK 1"
    assert counter(api, "bench_pending") > 0
    saved = api("checkpoint_export_saved 2 0")
    assert counter(api, "bench_pending") > 0
    assert saved == api("checkpoint_export 2 0")
    api("fill 2 0 0 24 16 4444")
    assert counter(api, "bench_pending") > 0
    assert api("checkpoint_export_saved 2 0") == saved
    assert counter(api, "bench_pending") > 0
    assert api("checkpoint_compare_saved") == "OK 0"
    assert counter(api, "bench_pending") > 0
    assert api("checkpoint_export 2 0") != saved
    # An invalid trailing run can fail after writing the first pixel.
    before = pages(api)
    assert api("checkpoint_begin") == "OK"
    assert api.api.bench_command(b"page_pixels 2 0 R1:ffffffffX").startswith(b"ERR")
    assert api("checkpoint_rollback") == "OK"
    assert pages(api) == before, "partially restored pixels escaped rollback"
    # Failed loading must leave both the live frame and the previous save intact.
    assert api("checkpoint_begin") == "OK"
    api("fill 2 0 0 24 16 999")
    assert api("checkpoint_capture") == "OK"
    replacement = api("checkpoint_export_saved 2 0")
    assert replacement != saved
    api("release 2")
    api("create 2 24 16 0")
    assert api("checkpoint_compare_saved") == "OK 0"
    assert api("checkpoint_rollback") == "OK"
    assert pages(api) == before and api("checkpoint_export_saved 2 0") == saved
    assert api("checkpoint_begin") == "OK"
    api("fill 2 0 0 24 16 999")
    assert api("checkpoint_capture") == "OK"
    assert api("checkpoint_commit") == "OK"
    assert api("checkpoint_export_saved 2 0") == replacement
    return True


def fuzz(reference, current, sequences=64, commands=40):
    rng = random.Random(0xC8C92026)
    total = 0
    for sequence in range(sequences):
        current.api.bench_scaled_modify(int(sequence >= sequences // 2))
        current.api.bench_forward(int(sequence >= sequences // 2))
        colors = [rng.randrange(1 << 24) for _ in range(6)]
        for api in (reference, current):
            setup_pages(api)
            for handle, color in zip(range(1, 7), colors, strict=True):
                api(f"fill {handle} 0 0 17 13 {color}")
        history = []
        for step in range(commands):
            choice = rng.randrange(15)
            source, destination = rng.sample(range(1, 5), 2)
            sx, sy = rng.randrange(-2, 18), rng.randrange(-2, 14)
            width, height = rng.randrange(1, 20), rng.randrange(1, 16)
            dx, dy = rng.randrange(-2, 18), rng.randrange(-2, 14)
            if choice == 0:
                request = f"fill {destination} {dx} {dy} {width} {height} {rng.randrange(1 << 24)}"
            elif choice == 1:
                request = f"extfill {destination} {dx} {dy} {width} {height} {rng.randrange(1 << 24)} {rng.randrange(256)}"
            elif choice == 2:
                request = f"copy {source} {sx} {sy} {width} {height} {destination} {dx} {dy}"
            elif choice == 3:
                request = f"extcopy {source} {sx} {sy} {width} {height} {destination} {dx} {dy} {rng.randrange(256)}"
            elif choice == 4:
                dw, dh = rng.randrange(1, 24), rng.randrange(1, 20)
                angle = 0 if step % 3 else 15
                xs, ys = dw / width, dh / height
                if step % 7 == 0:
                    xs = -xs
                if step % 11 == 0:
                    ys = -ys
                request = f"modify {source} {sx} {sy} {width} {height} {destination} {dx} {dy} {dw} {dh} {angle} {xs!r} {ys!r}"
            elif choice == 5:
                request = f"set {destination} {rng.randrange(17)} {rng.randrange(13)} {rng.randrange(1 << 24)}"
            elif choice == 6:
                request = f"get {destination} {rng.randrange(17)} {rng.randrange(13)}"
            elif choice == 7:
                request = f"pixel {destination} {rng.randrange(17)} {rng.randrange(13)}"
            elif choice == 8:
                request = f"sepia {destination} {dx} {dy} {width} {height} {rng.randrange(1 << 24)} {rng.randrange(1 << 24)} {rng.randrange(-1, 256)}"
            elif choice == 9:
                request = f"swap {source} {sx} {sy} {width} {height} {destination} {dx} {dy}"
            elif choice == 10:
                request = f"mosaic {source} {sx} {sy} {width} {height} {destination} {dx} {dy} {rng.randrange(1, 6)} {rng.randrange(1 << 24)}"
            elif choice == 11:
                request = f"blitmod {destination} {source} {dx} {dy} {rng.randrange(1, 18)} {rng.randrange(1, 14)} {rng.randrange(1 << 32)}"
            elif choice == 12:
                request = f"drawmode {source} {rng.randrange(5)}"
            elif choice == 13:
                mask = rng.choice((0, 5, 6))
                request = f"antidata {destination} {mask}"
            else:
                request = f"paste {destination} {source} {sx} {sy} {width} {height} {dx} {dy} 1 1 0 {rng.randrange(255)} 0"
            history.append(request)
            replies = [api(request) for api in (reference, current)]
            assert replies[0] == replies[1], (sequence, step, request, replies)
            total += 1
            if step % 10 == 9:
                # Compare delayed export with the original CPU replay path,
                # including raw alpha and masks after arbitrary commands.
                assert current("checkpoint_capture") == "OK"
                for handle in range(1, 7):
                    actual_chunk = current(f"checkpoint_export_saved {handle} 0")
                    expected_chunk = reference(f"checkpoint_export {handle} 0")
                    assert actual_chunk == expected_chunk, (sequence, step, handle, history)
                expected, actual = pages(reference), pages(current)
                assert expected == actual, (sequence, step, page_difference(expected, actual), history)
        expected, actual = pages(reference), pages(current)
        assert expected == actual, (sequence, "final", page_difference(expected, actual))
    return {"sequences": sequences, "commands": total, "pixel_compares": sequences * 5}


def run():
    folder = archive_dir("deferred_precision_barrier")
    environment = msvc_environment()
    providers = []
    try:
        sources = []
        for label in ("reference", "current"):
            target = folder / label
            target.mkdir()
            source = target / "portable_pixels.cpp"
            generate_portable_pixels.generate(source)
            with source.open("a", encoding="utf8") as stream:
                stream.write(EXPORTS)
            shutil.copy2(ROOT / "player/core/deferred_pixels.inc", target / "deferred_pixels.inc")
            sources.append(source)
        assert sha256(sources[0]) == sha256(sources[1])
        reference = build(folder / "reference", sources[0], environment)
        providers.append(reference)
        current = build(folder / "current", sources[1], environment)
        providers.append(current)
        configure(reference, precise=False, scaled=False, forward=False)
        configure(current, precise=True, scaled=True, forward=True)
        directed = directed_barrier(reference, current)
        forwarded = deferred_forward(reference, current)
        saved_point = saved_point_uses_deferred_pixels(current)
        fuzz_result = fuzz(reference, current)
        report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
                  "scope": "Identical generated CPU provider DLLs; runtime switches select global replay versus precise barriers and disable scaled/forward paths in the reference; full raw RGBA plus page metadata comparisons",
                  "directed_barrier": directed, "deferred_source_forward": forwarded,
                  "saved_point_uses_deferred_pixels": saved_point,
                  "fuzz": fuzz_result, "generated_provider_sha256": sha256(sources[0]),
                  "source_sha256": sha256(ROOT / "player/core/deferred_pixels.inc"),
                  "evidence": str(folder.relative_to(ROOT))}
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/deferred_precision_barrier_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
    finally:
        for provider in providers:
            handle = provider.api._handle
            provider.api = None
            free = ctypes.windll.kernel32.FreeLibrary
            free.argtypes, free.restype = [ctypes.c_void_p], ctypes.c_int
            if not free(ctypes.c_void_p(handle)):
                raise OSError("failed to unload precision barrier provider")
        for path in folder.rglob("*"):
            if path.is_file() and path.suffix.lower() in {".dll", ".obj", ".lib", ".exp", ".pdb", ".ilk"}:
                path.unlink()


if __name__ == "__main__":
    run()
