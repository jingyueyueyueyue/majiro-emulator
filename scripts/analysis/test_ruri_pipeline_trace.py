"""Replay actual Ruri source graphics through CPU and deferred pixel providers."""
from collections import Counter
import ctypes
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("build", "convert")]
from build_player_core import msvc_environment
from generate_portable_pixels import generate
from majiro_arc import Archive
from majiro_image import Decoder
from port_common import ROOT, timestamp, write_json
from ruri_source_session import GAME, RuriSession
from test_ruri_transaction_replay import Replay, BASE
from PIL import Image, ImageDraw, ImageFont

HOST = r'''
#include "portable_pixels.hpp"
#include <fstream>
#include <stdexcept>
static std::vector<uint8_t> frame;
static int width=0,height=0;
static uint64_t gpu_frames=0,uploaded_bytes=0;
static std::set<uint64_t> ids;
static majiro::Image load(const std::string& name){
 std::ifstream in(name,std::ios::binary);if(!in)throw std::runtime_error("trace image missing: "+name);
 uint32_t meta[3];in.read(reinterpret_cast<char*>(meta),sizeof(meta));majiro::Image image;image.width=meta[0];image.height=meta[1];
 in.read(reinterpret_cast<char*>(image.palette.data()),image.palette.size());image.rgba.resize(size_t(meta[0])*meta[1]*4);
 in.read(reinterpret_cast<char*>(image.rgba.data()),image.rgba.size());if(meta[2]){image.indices.resize(size_t(meta[0])*meta[1]);in.read(reinterpret_cast<char*>(image.indices.data()),image.indices.size());}
 if(!in)throw std::runtime_error("truncated trace image");return image;
}
extern "C" __declspec(dllexport)void trace_install(int gpu){
 majiro::pixels::Host host;host.load=[](const std::string& path,bool){return load(path);};
 host.glyphs=[](const std::string& path,int,const std::vector<int>&,const std::string&,bool){auto image=load(path);majiro::pixels::GlyphRaster out;
  out.width=image.width;out.height=image.height;for(size_t at=0;at<image.rgba.size();at+=4)out.alpha.push_back(image.rgba[at]);return out;};
 host.present_frame=[](int w,int h,const std::vector<uint8_t>& bytes,bool){width=w;height=h;frame=bytes;return true;};
 host.display_list=[](const majiro::render::DisplayList& list){width=list.width;height=list.height;frame=majiro::render::materialize(list);++gpu_frames;
  for(const auto& draw:list.draws)for(const auto* texture:{&draw.texture,&draw.mask})if(texture->rgba&&ids.insert(texture->identity).second)uploaded_bytes+=texture->rgba->size();return true;};
 host.png=[](const std::string&,int,int,const std::vector<uint8_t>&){};
 majiro::pixels::install(std::move(host));majiro::pixels::display_lists(gpu!=0);frame.clear();ids.clear();gpu_frames=uploaded_bytes=0;
}
extern "C" __declspec(dllexport)const char* trace_command(const char* request){static std::string response;response=majiro::pixels::command(request);return response.c_str();}
extern "C" __declspec(dllexport)const uint8_t* trace_frame(size_t* size){*size=frame.size();return frame.data();}
extern "C" __declspec(dllexport)uint64_t trace_gpu_frames(){return gpu_frames;}
extern "C" __declspec(dllexport)uint64_t trace_upload_bytes(){return uploaded_bytes;}
extern "C" __declspec(dllexport)uint64_t trace_texture_ids(){return ids.size();}
'''


def capture(folder):
    baseline = BASE / "before/player/runtime/player_boot.lua"
    baseline_vm = BASE / "before/player/runtime/majiro_vm.lua"
    baseline_available = baseline.is_file() and baseline_vm.is_file()
    session = Replay((baseline if baseline_available else ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8"),
                     baseline_vm.read_text(encoding="utf8") if baseline_available else None)
    checkpoints = []
    def mark(name):
        checkpoints.append({"name": name, "request_count": len(session.requests), "summary": session.summary()})
    def drive(limit, condition):
        for _ in range(limit):
            session.advance()
            if condition():
                return True
        return False
    state = session.system["state"]
    session.title()
    title = bool(state["ui_waiting"])
    mark("title")
    if title:
        area = state["ui_areas"][1]["args"]
        pointer = {"x": area[2] + area[4] / 2, "y": area[3] + area[5] / 2}
        session.advance(dict(pointer, buttons=0, held_buttons=0), limit=26)
        mark("hover_intermediate_anti0")
        session.advance(dict(pointer, buttons=0, held_buttons=0))
        mark("hover_completed_anti192")
        session.advance(dict(pointer, buttons=1, held_buttons=1))
        session.advance(dict(pointer, buttons=0, held_buttons=0))
        drive(5000, lambda: bool(state["reading_wait"]))
        mark("first_console_page")
        for number in range(3):
            for _ in range(40):
                session.advance()
            old = state["reading_generation"] or 0
            session.advance({"x": 600, "y": 350, "buttons": 1, "held_buttons": 1})
            session.advance({"x": 600, "y": 350, "buttons": 0, "held_buttons": 0})
            drive(3000, lambda: bool(state["reading_wait"] and (state["reading_generation"] or 0) > old))
            mark("console_click_" + str(number + 1))
        session.advance({"x": 600, "y": 350, "buttons": 2, "held_buttons": 2})
        session.advance({"x": 600, "y": 350, "buttons": 0, "held_buttons": 0})
        drive(2000, lambda: bool(state["ui_waiting"] and not state["reading_wait"] and state["ui_areas"] and len(state["ui_areas"])))
        mark("right_click_menu")
    write_json(folder / "20261203_source_requests.json", session.requests)
    write_json(folder / "20261203_source_checkpoints.json", checkpoints)
    return session.requests, checkpoints, baseline_available


class Images:
    def __init__(self, folder):
        self.folder = folder
        self.members = {}
        # Majiro precedence: fastdata before data; this uses original resources.
        for name in ("fastdata.arc", "data2.arc", "data.arc"):
            for member in Archive(GAME / name).members:
                self.members.setdefault(member.name.casefold(), member)
        self.decoder = Decoder(self)
        self.lookup = self.members
        self.saved = {}
        self.fonts = {}
        catalogue = RuriSession().images
        self.production_names = {row["file"]: name for name,row in catalogue.items()}

    @staticmethod
    def key(name):
        return name.replace("\\", "/").casefold()

    def get(self, name):
        return self.members[self.key(name)]

    def resolve(self, name, extensions=()):
        for candidate in (name, *(name + ext for ext in extensions)):
            if self.key(candidate) in self.members:
                return self.get(candidate)
        raise ValueError("original Ruri image missing: " + name)

    def write(self, image, name, indexed=False):
        path = self.folder / (str(len(self.saved)) + ".bin")
        rgba = image.convert("RGBA").tobytes()
        palette = bytes((image.getpalette() or [])[:768]) if indexed else bytes(768)
        palette = palette.ljust(768, b"\0")
        path.write_bytes(struct.pack("<III", image.width, image.height, int(indexed)) + palette + rgba + (image.tobytes() if indexed else b""))
        self.saved[name] = path
        return str(path)

    def image(self, name, alpha, indexed):
        marker = (name, alpha, indexed)
        if marker in self.saved:
            return str(self.saved[marker])
        deployed = GAME / "player-data" / name
        if deployed.is_file():
            image = Image.open(deployed).copy()
            if indexed and image.mode != "P":
                raise ValueError("indexed source asset lost palette: " + name)
        else:
            original = self.production_names.get(name, name)
            image, _ = self.decoder.rgba(original) if alpha and not indexed else self.decoder.pixels(original)
        return self.write(image, marker, indexed)

    def glyph(self, request):
        marker = ("glyph", request)
        if marker in self.saved:
            return str(self.saved[marker])
        rows = request.split("\n");values = rows[0].split();height = int(values[4]);message = rows[-1]
        widths = list(map(int, rows[2].split())) if values[0] == "glyphs" else [max(1, height // 2)] * len(message)
        width = max(1, sum(widths));alpha = Image.new("L", (width, height), 0)
        font = self.fonts.setdefault(height, ImageFont.truetype(str(GAME / "player-data/font/SourceHanSansSC-Regular.otf"), height))
        draw = ImageDraw.Draw(alpha);x = 0
        for character, advance in zip(message, widths):
            draw.text((x, 0), character, font=font, fill=255, anchor="lt");x += advance
        return self.write(alpha.convert("RGBA"), marker)

    def request(self, request):
        operation = request.split(None, 1)[0]
        if operation in ("load", "load8"):
            op, handle, alpha, name = request.split(" ", 3)
            return " ".join((op, handle, alpha, self.image(name, bool(int(alpha)), op == "load8")))
        if operation in ("glyphs", "text"):
            rows = request.split("\n");rows[1] = self.glyph(request)
            return "\n".join(rows)
        return request


def libraries(folder):
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    host = folder / "20261203_trace_host.cpp"
    host.write_text("#include <set>\n" + HOST, encoding="ascii")
    paths = {}
    previous = ROOT / "archive/2026-12/20261203_render_followup/deferred_before"
    modes = ("before", "after") if all((previous / p).is_file() for p in ("portable_pixels_wrapper.inc", "deferred_pixels.inc")) else ("after",)
    for mode in modes:
        target = folder / mode;target.mkdir(exist_ok=True)
        generated = target / "portable_pixels.cpp";generate(generated)
        if mode == "before":
            import generate_portable_pixels as generator
            old = (previous / "portable_pixels_wrapper.inc").read_text(encoding="utf8")
            native = (ROOT / "player/native/majiro_pixels.cpp").read_text(encoding="utf8")
            body = generator.section(native, "struct Page {", "static ComPtr<IWICImagingFactory> factory()")
            body = body[:body.index("static void checked(")] + body[body.index("static size_t used()") :]
            body = body.replace("static std::vector<std::wstring> private_fonts;\n", "")
            text = old.replace("/*PAGE_ALGORITHMS*/", body + "\n" + generator.section(native, "static void composite(", "static std::wstring save_path("))
            text = text.replace("/*BASIC_OPERATIONS*/", generator.section(native, '    if(op=="create")', '    if(op=="glyphs")'))
            text = text.replace("/*ADVANCED_OPERATIONS*/", generator.section(native, '    if(op=="modify")', 'extern "C" __declspec(dllexport) char* __cdecl RuriPixels('))
            generated.write_text(text, encoding="utf8")
            shutil.copy2(previous / "deferred_pixels.inc", target / "deferred_pixels.inc")
        binary = target / ("trace_" + mode + ".dll")
        args = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/LD", "/DNOMINMAX", "/fp:strict", "/utf-8",
                "/I" + str(target), "/I" + str(ROOT / "player/core"), str(generated), str(host),
                "/Fo" + str(target) + os.sep, "/Fe" + str(binary)]
        result = subprocess.run(args, capture_output=True, env=environment, cwd=target, timeout=120)
        (target / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(result.stdout.decode("utf8", "replace")[-4000:])
        paths[mode] = binary
    cpu = folder / "trace_cpu.dll";shutil.copy2(paths["after"], cpu);paths["cpu"] = cpu
    result = {}
    for mode, path in paths.items():
        dll = ctypes.CDLL(str(path));dll.trace_install.argtypes = [ctypes.c_int];dll.trace_install(mode != "cpu")
        dll.trace_command.argtypes = [ctypes.c_char_p];dll.trace_command.restype = ctypes.c_char_p
        dll.trace_frame.argtypes = [ctypes.POINTER(ctypes.c_size_t)];dll.trace_frame.restype = ctypes.c_void_p
        for name in ("trace_gpu_frames", "trace_upload_bytes", "trace_texture_ids"):
            getattr(dll, name).restype = ctypes.c_uint64
        result[mode] = dll
    return result


def run():
    folder = ROOT / "archive/2026-12/20261203_render_followup/ruri_pipeline"
    folder.mkdir(parents=True, exist_ok=True)
    if not (GAME / "player-data/scripts/catalogue.lua").is_file():
        report = {"timestamp": timestamp(), "status": "skipped_missing_source_game", "device_accessed": False,
                  "reason": "RURINOKASANE original deployed script catalogue is unavailable", "source": str(GAME)}
        write_json(ROOT / "reports/rurinokasane_pipeline_flicker.json", report)
        return report
    requests, checkpoints, source_baseline = capture(folder)
    print("captured", len(requests), "requests", [p["name"] for p in checkpoints], flush=True)
    images = Images(folder)
    providers = libraries(folder)
    counts = Counter();frames = 0;failures = {mode: [] for mode in providers if mode != "cpu"}
    checkpoint_indices = {point["request_count"] - 1: point["name"] for point in checkpoints}
    saved_frames = {}
    for index, row in enumerate(requests):
        request = row["request"];operation = request.split(None, 1)[0]
        if operation == "batch":
            continue  # The source observer already retained each batch child.
        counts[operation] += 1;request = images.request(request)
        for mode, dll in providers.items():
            reply = dll.trace_command(request.encode("utf8")).decode("utf8")
            if not reply.startswith("OK"):
                raise RuntimeError(mode + " " + row["request"][:160] + ": " + reply)
        if operation not in ("present", "presentview", "presentzoom"):
            continue
        frames += 1
        def pixels(mode):
            size = ctypes.c_size_t();pointer = providers[mode].trace_frame(ctypes.byref(size))
            return ctypes.string_at(pointer, size.value)
        expected = pixels("cpu")
        for mode in failures:
            actual = pixels(mode)
            if actual != expected:
                failures[mode].append({"request_index": index, "clock": row["clock"], "script": row["script"],
                                       "first_different_byte": next((n for n, pair in enumerate(zip(actual, expected)) if pair[0] != pair[1]), -1)})
        if index in checkpoint_indices:
            name = checkpoint_indices[index]
            saved_frames[name] = expected
            Image.frombytes("RGBA", (1280, 720), expected).save(folder / ("20261203_" + name + ".png"))
        if frames % 100 == 0:
            print("replayed", frames, "frames", flush=True)
    hover = {"source_baseline_available": source_baseline, "host_slice_steps": 26}
    if source_baseline:
        import numpy as np
        intermediate = saved_frames["hover_intermediate_anti0"]
        complete = saved_frames["hover_completed_anti192"]
        changed = np.any(np.frombuffer(intermediate, dtype="uint8").reshape(720,1280,4) != np.frombuffer(complete,dtype="uint8").reshape(720,1280,4),axis=2)
        ys,xs = np.nonzero(changed)
        hover.update({"changed_pixels": int(changed.sum()), "affected_bbox_xyxy": [int(xs.min()),int(ys.min()),int(xs.max())+1,int(ys.max())+1],
                      "before_published_intermediate_frames": 1})
        current = Replay((ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8"))
        current.title();start_frames=len(current.frames)
        current.advance({"x":172,"y":242,"buttons":0,"held_buttons":0},limit=26)
        hover["after_published_intermediate_frames"] = len(current.frames)-start_frames
        current.advance({"x":172,"y":242,"buttons":0,"held_buttons":0})
        finished_index=next(point["request_count"]-1 for point in checkpoints if point["name"]=="hover_completed_anti192")
        finished_request=requests[finished_index]["request"]
        hover["after_completed_request_identical"] = current.frames[-1]["request"] == finished_request
        def non_publication(rows):
            return [row["request"] for row in rows if row["request"].split(None,1)[0] not in ("present","presentview","presentzoom")]
        hover["after_nonpublication_operations_identical"] = non_publication(current.requests) == non_publication(requests[:finished_index+1])
        assert hover["changed_pixels"] > 0 and hover["after_published_intermediate_frames"] == 0 and hover["after_completed_request_identical"]
        assert hover["after_nonpublication_operations_identical"]
    report = {"timestamp": timestamp(), "status": "passed" if not failures["after"] else "failed", "device_accessed": False,
              "source": str(GAME / "player-data/scripts"), "source_mode": "original deployed Lua scripts; original ARC RCT/RC8 resources decoded by production decoder; asset names mapped from deployed catalogue",
              "scope": "Actual production PLAYER_TICK; public source start, title pointer hover sliced at 26 instructions, first-button click, three console clicks, right-click pause menu; identical recorded commands to production CPU/deferred providers; full RGBA vectors compared; offline PIL font raster shared by all providers, not Android glyphs/WindowSurface/SurfaceFlinger",
              "requests": len(requests), "frames": frames, "operations": dict(counts), "checkpoints": checkpoints,
              "before_mismatched_frames": len(failures["before"]) if "before" in failures else None, "after_mismatched_frames": len(failures["after"]),
              "mismatches": failures, "decoded_images_and_glyphs": len(images.saved),
              "title_hover_pixels": hover,
              "movie_stop_retained_overlay": {"before": 1, "after": 0, "evidence": "single_swap_presentation_tests.json; explicit failing pre-fix ANGLE assertion archived"}}
    for mode in failures:
        report[mode] = {"gpu_frames": providers[mode].trace_gpu_frames(), "texture_ids": providers[mode].trace_texture_ids(), "upload_demand_bytes": providers[mode].trace_upload_bytes()}
    for provider in providers.values():
        ctypes.windll.kernel32.FreeLibrary(ctypes.c_void_p(provider._handle))
    removed_count=removed_bytes=0
    for pattern in ("*.dll", "*.obj", "*.lib", "*.exp", "*.bin"):
        for binary in folder.rglob(pattern):
            removed_count+=1;removed_bytes+=binary.stat().st_size
            binary.unlink()
    report["temporary_cleanup"]={"files_removed":removed_count,"bytes_removed":removed_bytes,"scope":str(folder)}
    write_json(folder / "20261203_report.json", report)
    write_json(ROOT / "reports/rurinokasane_pipeline_flicker.json", report)
    print(json.dumps({key: report[key] for key in ("status", "requests", "frames", "before_mismatched_frames", "after_mismatched_frames", "before", "after", "title_hover_pixels") if key in report}), flush=True)
    return report


if __name__ == "__main__":
    run()
