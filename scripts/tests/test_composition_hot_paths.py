"""Byte-compare and benchmark C3/C4/C5/C6/C11 composition hot paths."""
from pathlib import Path
import argparse
import ctypes
import json
import math
import random
import statistics
import subprocess
import sys
import time

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert", "tests")]
from benchmark_composition import Provider
from build_player_core import msvc_environment
import generate_portable_pixels
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from test_modify_inplace import compare_axis_cases, compare_cases, setup_pair, sumire_affine_benchmark

DEFINES = [f"MAJIRO_PIXELS_DISABLE_C{item}" for item in (3, 4, 5, 6, 11)]

HOST_APPEND = r'''
extern "C" __declspec(dllexport) void bench_indexed_input(
    unsigned w, unsigned h, const uint8_t* indices) {
    input.width = w; input.height = h;
    input.rgba.resize(size_t(w) * h * 4);
    input.indices.assign(indices, indices + size_t(w) * h);
    for (unsigned n = 0; n < 256; ++n)
        input.palette[n * 3] = input.palette[n * 3 + 1] = input.palette[n * 3 + 2] = uint8_t(n);
}

static majiro::render::DisplayList hot_list;
static std::vector<uint8_t> hot_list_output;

extern "C" __declspec(dllexport) void bench_display_prepare_case(
    unsigned width, unsigned height, int scenario, uint32_t clear) {
    using namespace majiro::render;
    hot_list = DisplayList(); hot_list.width = int(width); hot_list.height = int(height); hot_list.clear = clear;
    if (scenario == 2) return;
    const size_t bytes = size_t(width) * height * 4;
    auto texture_bytes = std::make_shared<std::vector<uint8_t>>(bytes);
    auto mask_bytes = std::make_shared<std::vector<uint8_t>>(bytes);
    auto texture = Texture(); texture.identity = 1; texture.width = int(width); texture.height = int(height);
    texture.rgba = texture_bytes;
    auto mask = Texture(); mask.identity = 2; mask.width = int(width); mask.height = int(height);
    mask.rgba = mask_bytes;
    for (size_t n = 0; n < bytes; ++n) {
        (*texture_bytes)[n] = uint8_t(n * 37 + 11);
        (*mask_bytes)[n] = uint8_t(n * 19 + 7);
    }
    if (scenario == 3) for (size_t n = 0; n < size_t(width) * height; ++n)
        (*texture_bytes)[n * 4 + 3] = uint8_t(n % 3 == 0 ? 0 : n % 3 == 1 ? 1 : 255);
    Draw base; base.texture = texture; base.kind = Draw::copy; base.source_alpha = true;
    base.left = 0; base.top = 0; base.right = int(width); base.bottom = int(height);
    auto identity_samples = [&](Draw& draw) {
        draw.samples_x.resize(width); draw.samples_y.resize(height);
        for (unsigned x = 0; x < width; ++x) draw.samples_x[x] = int32_t(x);
        for (unsigned y = 0; y < height; ++y) draw.samples_y[y] = int32_t(y);
    };
    if (scenario == 3) {
        Draw transparent = base; transparent.kind = Draw::extcopy; transparent.anti = 255;
        hot_list.draws.push_back(transparent);
        Draw partial = base; partial.kind = Draw::composite; partial.effective_alpha = true; partial.anti = 0;
        partial.left = int(width) / 3; partial.right = int(width) - 1;
        partial.top = int(height) / 3; partial.bottom = int(height) - 1;
        identity_samples(partial); hot_list.draws.push_back(std::move(partial));
        return;
    }
    if (scenario == 4) {
        Draw linear = base; linear.kind = Draw::extcopy; linear.anti = 0;
        linear.right = std::max(1, int(width) - 1); linear.bottom = std::max(1, int(height) - 1);
        hot_list.draws.push_back(linear);
        Draw partial = base; partial.kind = Draw::composite; partial.effective_alpha = true; partial.anti = 17;
        partial.left = int(width) / 2; partial.top = int(height) / 2;
        identity_samples(partial); hot_list.draws.push_back(std::move(partial));
        return;
    }
    hot_list.draws.push_back(base);
    for (int n = 0; n < 4; ++n) {
        Draw draw = base; draw.kind = Draw::extcopy; draw.anti = 17 + n * 31;
        draw.left = int(width) / 16; draw.right = int(width) - draw.left;
        draw.top = int(height) * n / 4; draw.bottom = int(height) * (n + 1) / 4;
        hot_list.draws.push_back(draw);
    }
    if (scenario == 1) {
        Draw modulated = base; modulated.kind = Draw::modulated; modulated.mask = mask;
        modulated.color = 0xa0123456u;
        hot_list.draws.push_back(modulated);
        Draw generic = base; generic.kind = Draw::composite; generic.source_alpha = true;
        generic.effective_alpha = true; generic.anti = 23;
        generic.samples_x.resize(width); generic.samples_y.resize(height);
        for (unsigned x = 0; x < width; ++x) generic.samples_x[x] = int32_t(x / 2);
        for (unsigned y = 0; y < height; ++y) generic.samples_y[y] = int32_t(y / 2);
        hot_list.draws.push_back(generic);
        if (width >= 32 && height >= 32) {
            Draw glyph; glyph.kind = Draw::glyph_batch;
            glyph.texture.identity = 3; glyph.texture.width = 64; glyph.texture.height = 20;
            auto glyph_bytes = std::make_shared<std::vector<uint8_t>>(64 * 20 * 4);
            glyph.texture.rgba = glyph_bytes;
            for (size_t n = 0; n < glyph_bytes->size(); ++n)
                (*glyph_bytes)[n] = uint8_t(n * 13 + 29);
            glyph.left = 0; glyph.top = 0; glyph.right = int(width); glyph.bottom = int(height);
            glyph.color = 0xc04080ffu;
            auto batch = std::make_shared<GlyphBatch>();
            batch->positions.push_back({0, 3, 5}); batch->positions.push_back({0, 19, 7});
            glyph.glyphs = std::move(batch); hot_list.draws.push_back(std::move(glyph));
        }
    }
}

extern "C" __declspec(dllexport) void bench_display_prepare(
    unsigned width, unsigned height, int scenario) {
    bench_display_prepare_case(width, height, scenario, 0);
}

extern "C" __declspec(dllexport) void bench_display_materialize(int opaque) {
    hot_list_output = majiro::render::materialize(hot_list, opaque != 0);
}
extern "C" __declspec(dllexport) const uint8_t* bench_display_frame(size_t* size) {
    *size = hot_list_output.size(); return hot_list_output.data();
}
'''

PROVIDER_APPEND = r'''
extern "C" __declspec(dllexport) const char* bench_typed(
    const char* operation, const int64_t* values, size_t count) {
    static std::string response;
    response = majiro::pixels::command_typed(operation, values, count);
    return response.c_str();
}
extern "C" __declspec(dllexport) void bench_display_lists(int enabled) {
    majiro::pixels::display_lists(enabled != 0);
}
extern "C" __declspec(dllexport) void bench_flush() { majiro::pixels::gpu_flush(); }
extern "C" __declspec(dllexport) uint64_t bench_text_commands() {
    return majiro::pixels::benchmark_text_commands;
}
'''


class HotProvider(Provider):
    def __init__(self, dll):
        super().__init__(dll)
        self.api.bench_typed.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_int64), ctypes.c_size_t]
        self.api.bench_typed.restype = ctypes.c_char_p
        self.api.bench_indexed_input.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_char_p]
        self.api.bench_indexed_input.restype = None
        self.api.bench_display_lists.argtypes = [ctypes.c_int]
        self.api.bench_display_lists.restype = None
        self.api.bench_flush.argtypes = []
        self.api.bench_flush.restype = None
        self.api.bench_text_commands.argtypes = []
        self.api.bench_text_commands.restype = ctypes.c_uint64
        self.api.bench_display_prepare.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_int]
        self.api.bench_display_prepare.restype = None
        self.api.bench_display_prepare_case.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_int, ctypes.c_uint32]
        self.api.bench_display_prepare_case.restype = None
        self.api.bench_display_materialize.argtypes = [ctypes.c_int]
        self.api.bench_display_materialize.restype = None
        self.api.bench_display_frame.argtypes = [ctypes.POINTER(ctypes.c_size_t)]
        self.api.bench_display_frame.restype = ctypes.c_void_p

    def typed(self, operation, values):
        data = (ctypes.c_int64 * len(values))(*values)
        reply = self.api.bench_typed(operation.encode(), data, len(values)).decode()
        if not reply.startswith("OK"):
            raise RuntimeError(f"typed {operation}: {reply}")
        return reply

    def indexed_input(self, width, height, indices):
        self.api.bench_indexed_input(width, height, bytes(indices))

    def display_bytes(self, opaque=True):
        self.api.bench_display_materialize(1 if opaque else 0)
        size = ctypes.c_size_t()
        address = self.api.bench_display_frame(ctypes.byref(size))
        return ctypes.string_at(address, size.value)


def instrument_generated(source):
    text = source.read_text(encoding="utf8")
    anchor = 'std::string command(const std::string& request) {\n    try {'
    if text.count(anchor) != 1:
        raise RuntimeError("command instrumentation anchor changed")
    text = text.replace(anchor,
        'static uint64_t benchmark_text_commands=0;\n'
        'std::string command(const std::string& request) {\n'
        '    ++benchmark_text_commands;\n    try {')
    source.write_text(text + PROVIDER_APPEND, encoding="utf8")


def build(source, host, folder, environment, name, defines):
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / (name + ".dll")
    command = [str(compiler), "/nologo", "/LD", "/O2", "/EHsc", "/std:c++20", "/MT",
               "/I" + str(folder), "/I" + str(ROOT / "player/core"), str(source), str(host),
               *(f"/D{define}" for define in defines), "/Fe:" + str(binary)]
    result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=180)
    (folder / (name + "_compile.log")).write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(f"{name} compilation failed: {folder}")
    return binary


def summarize(samples):
    return {"median_ms": round(statistics.median(samples) / 1e6, 6),
            "p95_ms": round(sorted(samples)[math.ceil(len(samples) * .95) - 1] / 1e6, 6),
            "min_ms": round(min(samples) / 1e6, 6),
            "max_ms": round(max(samples) / 1e6, 6)}


def comparison(samples, rounds):
    result = {label: summarize(values) for label, values in samples.items()}
    before, after = result["before"]["median_ms"], result["after"]["median_ms"]
    result.update(rounds=rounds, median_speedup=round(before / after, 3) if after else None,
                  median_reduction_percent=round((before - after) * 100 / before, 2))
    return result


def load_rgba(api, handle, width, height, rgba, alpha=True):
    api.api.bench_input(width, height, rgba)
    api(f"load {handle} {1 if alpha else 0} bench")


def load_indexed(api, handle, width, height, indices):
    api.indexed_input(width, height, indices)
    api(f"load8 {handle} 0 bench")


def state(api):
    return api("checkpoint_export")


def compare_indexed_axis(reference, current):
    rng = random.Random(4102026)
    for case in range(72):
        width, height = 1 + rng.randrange(23), 1 + rng.randrange(17)
        source = [rng.randrange(256) for _ in range(width * height)]
        destination = rng.randbytes(width * height * 4)
        destination_mask = [rng.randrange(256) for _ in range(width * height)]
        for api in (reference, current):
            api("reset")
            load_indexed(api, 1, width, height, source)
            load_rgba(api, 2, width, height, destination)
            if case % 4 == 0:
                load_indexed(api, 4, width, height, destination_mask)
                api("antidata 2 4")
        sx, sy = rng.randrange(-2, width + 1), rng.randrange(-2, height + 1)
        sw, sh = rng.randrange(1, width + 2), rng.randrange(1, height + 2)
        dx, dy = rng.randrange(-2, width + 1), rng.randrange(-2, height + 1)
        xs, ys = (rng.randrange(1, width + 3) / sw), (rng.randrange(1, height + 3) / sh)
        if case % 13 == 0: xs = -xs
        if case % 17 == 0: ys = -ys
        request = f"modify 1 {sx} {sy} {sw} {sh} 2 {dx} {dy} {width} {height} 0 {xs!r} {ys!r}"
        assert reference(request) == current(request) == "OK", (case, request)
        assert state(reference) == state(current), (case, "indexed modify")
    return 72


def compare_tables(reference, current):
    rng = random.Random(5102026)
    for case in range(144):
        width, height = 1 + rng.randrange(19), 1 + rng.randrange(11)
        source, destination = rng.randbytes(width * height * 4), rng.randbytes(width * height * 4)
        controls = [rng.choice([0, 0, 0, 1, 1, 2, 63, 127, 254, 255]) for _ in range(width * height)]
        table = [rng.choice([0, 0, 0, 1, 2, 17, 63, 127, 128, 254, 255]) for _ in range(256)]
        for api in (reference, current):
            api("reset")
            load_rgba(api, 1, width, height, source)
            load_rgba(api, 2, width, height, destination)
            load_indexed(api, 3, width, height, controls)
            if case % 4 == 0:
                load_indexed(api, 4, width, height, [(n * 43 + case) & 255 for n in range(width * height)])
                api("antidata 2 4")
            elif case % 4 == 1:
                api("antidata 2 3")
        sx, sy = rng.randrange(-2, 2), rng.randrange(-2, 2)
        dx, dy = rng.randrange(-2, 2), rng.randrange(-2, 2)
        dest = 1 if case % 17 == 0 else 2
        if case % 13 == 0:
            request = f"fadetablecopy 1 {sx} {sy} {width} {height} {dest} {dx} {dy} 3 {case % 9} 8 {case % 2} {(case // 2) % 2}"
        else:
            request = f"tablecopy 1 {sx} {sy} {width} {height} {dest} {dx} {dy} 3 " + " ".join(map(str, table))
        assert reference(request) == current(request) == "OK", (case, request)
        assert state(reference) == state(current), (case, request)
    return 144


def compare_masked_copies(reference, current):
    rng = random.Random(3102026)
    for case in range(96):
        width, height = 1 + rng.randrange(21), 1 + rng.randrange(13)
        source, destination = rng.randbytes(width * height * 4), rng.randbytes(width * height * 4)
        masks = [[rng.randrange(256) for _ in range(width * height)] for _ in range(2)]
        for api in (reference, current):
            api("reset")
            load_rgba(api, 1, width, height, source)
            load_rgba(api, 2, width, height, destination)
            load_indexed(api, 3, width, height, masks[0]); api("antidata 1 3")
            load_indexed(api, 4, width, height, masks[1]); api("antidata 2 4")
        sx, sy = rng.randrange(-2, 2), rng.randrange(-2, 2)
        dx, dy = rng.randrange(-2, 2), rng.randrange(-2, 2)
        anti = (0, 1, 63, 127, 254)[case % 5]
        request = f"extcopy 1 {sx} {sy} {width} {height} 2 {dx} {dy} {anti} {3 if case % 3 == 0 else 4} 1"
        assert reference(request) == current(request) == "OK", (case, request)
        assert state(reference) == state(current), (case, "masked extcopy")
        if case % 6 == 0:
            request = f"copy 1 {sx} {sy} {width} {height} 1 {dx} {dy}"
            assert reference(request) == current(request) == "OK"
            assert state(reference) == state(current), (case, "aliased masked copy")
    return 96


def compare_display_lists(reference, current):
    cases = 0
    for width, height in ((1, 1), (31, 17), (64, 48), (127, 65)):
        for scenario in (0, 1):
            for api in (reference, current): api.api.bench_display_prepare(width, height, scenario)
            for opaque in (False, True):
                before, after = reference.display_bytes(opaque), current.display_bytes(opaque)
                assert before == after, (width, height, scenario, opaque)
                if opaque: assert all(after[n] == 255 for n in range(3, len(after), 4))
                cases += 1
    boundary_scenarios = (
        (2, ((1, 1), (7, 5))),
        (3, ((3, 2), (7, 5))),
        (4, ((1, 1), (5, 4), (9, 7))),
    )
    for scenario, sizes in boundary_scenarios:
        for width, height in sizes:
            for clear in (0, 0x00A1B2C3):
                for api in (reference, current):
                    api.api.bench_display_prepare_case(width, height, scenario, clear)
                for opaque in (False, True):
                    before, after = reference.display_bytes(opaque), current.display_bytes(opaque)
                    assert before == after, (width, height, scenario, clear, opaque)
                    if opaque: assert all(after[n] == 255 for n in range(3, len(after), 4))
                    initial = bytes((clear & 255, (clear >> 8) & 255, (clear >> 16) & 255, 255))
                    if scenario == 2:
                        expected = initial * (width * height)
                        assert before == after == expected, (width, height, clear, opaque)
                    if scenario == 3 or (scenario == 4 and width > 1):
                        at = ((height - 1) * width + (width - 1 if scenario == 3 else 0)) * 4
                        assert after[at:at + 4] == initial, (
                            width, height, scenario, clear, opaque, "untouched pixel")
                    cases += 1
    return cases


def compare_typed(reference, current):
    width, height = 13, 9
    cases = [
        ("mulfill", [1, 1, 1, 7, 5, 0x123456], False),
        ("copy", [1, 0, 0, width, height, 1, 1, 1], False),
        ("extcopy", [1, 0, 0, width, height, 2, 0, 0, 17, 3, 1], False),
        ("extfill", [2, 1, 1, 7, 5, 0x654321, 83], True),
        ("fill", [1, 1, 1, 7, 5, 0x243210], False),
    ]
    for operation, values, masked in cases:
        for api in (reference, current):
            api("reset"); api.api.bench_display_lists(1)
            load_rgba(api, 1, width, height, random.Random(101).randbytes(width * height * 4))
            load_rgba(api, 2, width, height, random.Random(202).randbytes(width * height * 4))
            if masked:
                load_indexed(api, 4, width, height, [(n * 29) & 255 for n in range(width * height)])
                api("antidata 2 4")
        before = [int(api.api.bench_text_commands()) for api in (reference, current)]
        assert reference.typed(operation, values) == current.typed(operation, values) == "OK"
        deltas = [int(api.api.bench_text_commands()) - start for api, start in zip((reference, current), before)]
        assert deltas[0] == 1, (operation, deltas)
        assert deltas[1] == (0 if operation != "fill" else 1), (operation, deltas)
        for api in (reference, current): api.api.bench_flush()
        assert state(reference) == state(current), (operation, "typed state")
    for api in (reference, current): api.api.bench_display_lists(0)
    return len(cases)


def benchmark_masked(reference, current, rounds):
    width, height = 1024, 576
    source = random.Random(3001).randbytes(width * height * 4)
    destination = random.Random(3002).randbytes(width * height * 4)
    mask = [(n * 37 + 11) & 255 for n in range(width * height)]
    request = f"extcopy 1 0 0 {width} {height} 2 0 0 0 4 1"
    for api in (reference, current):
        api("reset")
        load_rgba(api, 1, width, height, source); load_rgba(api, 2, width, height, destination)
        load_indexed(api, 3, width, height, mask); api("antidata 1 3")
        load_indexed(api, 4, width, height, mask); api("antidata 2 4")
    for _ in range(4): assert reference(request) == current(request) == "OK"
    samples = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            began = time.perf_counter_ns(); assert api(request) == "OK"
            samples[label].append(time.perf_counter_ns() - began)
    for n in range(0, width * height, 7919):
        x, y = n % width, n // width
        assert reference(f"pixel 2 {x} {y}") == current(f"pixel 2 {x} {y}")
        assert reference(f"pixel 4 {x} {y}") == current(f"pixel 4 {x} {y}")
    result = comparison(samples, rounds); result.update(width=width, height=height, request=request)
    return result


def benchmark_table(reference, current, rounds):
    width, height = 1024, 576
    source = random.Random(5001).randbytes(width * height * 4)
    destination = random.Random(5002).randbytes(width * height * 4)
    levels = [0, 17, 63, 127, 254, 255]
    controls = [levels[(x // 128 + y // 64) % len(levels)] for y in range(height) for x in range(width)]
    request = f"tablecopy 1 0 0 {width} {height} 2 0 0 3 " + " ".join(str(n) for n in range(256))
    for api in (reference, current):
        api("reset"); load_rgba(api, 1, width, height, source); load_rgba(api, 2, width, height, destination)
        load_indexed(api, 3, width, height, controls)
    for _ in range(4): assert reference(request) == current(request) == "OK"
    samples = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            began = time.perf_counter_ns(); assert api(request) == "OK"
            samples[label].append(time.perf_counter_ns() - began)
    for api in (reference, current): assert api("presentview 2 0 0 0 screen").startswith("OK")
    assert reference.frame_hash(width, height) == current.frame_hash(width, height)
    result = comparison(samples, rounds); result.update(width=width, height=height, request_shape="128x64 constant-alpha segments")
    return result


def benchmark_display(reference, current, rounds):
    width, height = 1024, 576
    for api in (reference, current): api.api.bench_display_prepare(width, height, 0)
    assert reference.display_bytes() == current.display_bytes()
    samples = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            began = time.perf_counter_ns(); api.display_bytes()
            samples[label].append(time.perf_counter_ns() - began)
    result = comparison(samples, rounds); result.update(width=width, height=height, draws=5)
    return result


def benchmark_typed(reference, current, rounds):
    width, height = 16, 16
    values = [1, 0, 0, width, height, 0x123456]
    for api in (reference, current):
        api("reset"); api.api.bench_display_lists(1)
        load_rgba(api, 1, width, height, random.Random(6001).randbytes(width * height * 4))
    samples = {"before": [], "after": []}
    for iteration in range(rounds):
        order = (("after", current), ("before", reference)) if iteration % 2 == 0 else (("before", reference), ("after", current))
        for label, api in order:
            began = time.perf_counter_ns(); assert api.typed("mulfill", values) == "OK"
            samples[label].append(time.perf_counter_ns() - began)
    assert state(reference) == state(current)
    result = comparison(samples, rounds); result.update(operation="mulfill", width=width, height=height)
    return result


def close(provider):
    handle = provider.api._handle
    provider.api = None
    free = ctypes.windll.kernel32.FreeLibrary
    free.argtypes, free.restype = [ctypes.c_void_p], ctypes.c_int
    if not free(ctypes.c_void_p(handle)):
        raise OSError("failed to unload composition hot-path provider")


def run(rounds=40):
    folder = archive_dir("composition_hot_paths")
    environment = msvc_environment()
    source = folder / "portable_pixels.cpp"
    generate_portable_pixels.generate(source)
    instrument_generated(source)
    host = folder / "composition_bench_host.cpp"
    host.write_text((ROOT / "scripts/tests/composition_bench_host.cpp").read_text(encoding="utf8") + HOST_APPEND,
                    encoding="utf8")
    providers = []
    try:
        reference_binary = build(source, host, folder, environment, "reference", DEFINES)
        current_binary = build(source, host, folder, environment, "current", [])
        reference = HotProvider(reference_binary); providers.append(reference)
        current = HotProvider(current_binary); providers.append(current)
        functional = {
            "modify": compare_cases(reference, current),
            "axis_aligned": compare_axis_cases(reference, current),
            "indexed_axis_aligned": compare_indexed_axis(reference, current),
            "table_copy": compare_tables(reference, current),
            "masked_copy": compare_masked_copies(reference, current),
            "display_list": compare_display_lists(reference, current),
            "typed_software": compare_typed(reference, current),
        }
        benchmarks = {
            "C3_masked_extcopy": benchmark_masked(reference, current, rounds),
            "C4_sumire_affine": sumire_affine_benchmark(reference, current, rounds),
            "C5_tablecopy": benchmark_table(reference, current, rounds),
            "C6_typed_mulfill": benchmark_typed(reference, current, max(400, rounds * 25)),
            "C11_display_materialize": benchmark_display(reference, current, rounds),
        }
        report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
                  "scope": "Windows x64 MSVC /O2 generated Android provider; same source with independent compile-time fallbacks; no Android/device timing",
                  "reference_defines": DEFINES, "generated_provider_sha256": sha256(source),
                  "functional_cases": functional, "benchmarks": benchmarks,
                  "source_sha256": {str(path.relative_to(ROOT)): sha256(path) for path in (
                      ROOT / "player/native/majiro_pixels.cpp",
                      ROOT / "player/core/portable_pixels_wrapper.inc",
                      ROOT / "player/core/display_list.hpp",
                      Path(__file__).resolve())}}
        write_json(folder / "report.json", report)
        print(json.dumps({"status": report["status"], "evidence": str(folder), "functional_cases": functional,
                          "benchmarks": benchmarks}, ensure_ascii=False))
        return report
    finally:
        for provider in providers: close(provider)
        for path in folder.rglob("*"):
            if path.is_file() and path.suffix.lower() in {".dll", ".obj", ".lib", ".exp", ".pdb", ".ilk"}:
                path.unlink()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=40)
    args = parser.parse_args()
    if args.rounds < 4: parser.error("--rounds must be at least 4")
    run(args.rounds)
