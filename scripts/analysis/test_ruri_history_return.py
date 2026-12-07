"""Replay the formal Chinese Ruri history round trip with native desktop pixels."""
from pathlib import Path
import argparse
from datetime import datetime
import importlib
import json
import sys
from zoneinfo import ZoneInfo

from PIL import Image, ImageChops, ImageDraw

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("analysis", "convert", "build")]
import audit_startup_resources as startup
import native_pixels
from desktop_pixel_session import PixelSession
from majiro_patch import Patch
from run_text_resource_candidate import java_build
from source_menu_navigation import open_story_history, visible
from test_desktop_game_batch import click, files_for, tick, settle
from test_story_entry_regressions import run_story
from port_common import ROOT, read_json, timestamp, write_json
from lua_bridge import table_value

WORKSPACE = next(p for p in ROOT.parents if (p / "games/MajiroGames/RURINOKASANE").is_dir())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pages", type=int, default=33)
    parser.add_argument("--cycles", type=int, default=3)
    parser.add_argument("--runtime", choices=("lua51", "luajit21"), default="lua51")
    parser.add_argument("--console-source", type=Path, help="read-only baseline runtime for before/after proof")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    stamp = datetime.now(ZoneInfo("Asia/Shanghai"))
    folder = args.output or WORKSPACE / "archive" / stamp.strftime("%Y-%m/%Y%m%d_%H%M%S_ruri_history_return")
    folder.mkdir(parents=True, exist_ok=True)
    game = {"id": "RURINOKASANE", "directory": str(WORKSPACE / "games/MajiroGames/RURINOKASANE")}
    plans, _ = java_build(ROOT, folder, read_json(ROOT / "reports/android_toolchain.json"), [game])
    startup.production_text_plans = lambda: {str(Path(g["root"]).resolve()): g for g in plans["games"]}
    startup.Patch = lambda: Patch(WORKSPACE / "recovered")
    startup.create_lua = lambda: importlib.import_module("lupa." + args.runtime).LuaRuntime(unpack_returned_tuples=True)
    original = native_pixels.Pixels.__init__
    def font_fixture(self, port=False, initialize_font=True):
        original(self, port, False)
        assert self("fontfile " + str(Path(game["directory"]) / "patches/fonts/SourceHanSansSC-Regular.otf")) == "OK"
    native_pixels.Pixels.__init__ = font_fixture
    class HistoryPixels(PixelSession):
        def __init__(self, *values, **kw):
            self.text_draws = []
            self.call_trace = []
            super().__init__(*values, **kw)
        def module(self, path):
            if args.console_source and path.replace("\\", "/").endswith("runtime/majiro_console.lua"):
                return args.console_source.read_text(encoding="utf8")
            return super().module(path)
        def graphics(self, request):
            if request.startswith(("glyphs ", "text ")):
                self.text_draws.append({"request": request, "frames": [
                    {"script": f["script"]["name"], "pc": self.vm["current_offset"]}
                    for f in self.vm["frames"].values()] if self.vm else []})
            return super().graphics(request)
    session = HistoryPixels(game, files_for(game), "local", folder / "pixels", seconds=120)
    report = {"status": "running", "timestamp": timestamp(), "device_accessed": False,
              "real_native_pixels": True, "formal_local_patch": True, "player_saves_used": False,
              "runtime": args.runtime}
    write_json(folder / "report.json", report)
    story = run_story(game, session.files, "local", args.pages, 240, session=session)
    report["story"] = story
    write_json(folder / "report.json", report)
    assert story["status"] == "passed", story
    settle(session, 1000, 4000)
    state = session.system["state"]
    def summary():
        return {"reading_wait": state["reading_wait"], "generation": state["reading_generation"],
                "console": table_value(state["console"]), "active_ui_script": state["active_ui_script"],
                "frames": [{"script": f["script"]["name"],
                            "offset": f["script"]["code"][f["index"]][1]}
                           for f in session.vm["frames"].values()]}
    trace_names = ("$console_cls", "$console_on", "$console_off", "$console_set", "$console_font",
                   "$console_redraw", "$histbuff_enable", "$histbuff_disable")
    for name in trace_names:
        original_call = session.system["providers"][name]
        def observe(vm, values, *rest, _name=name, _original=original_call):
            session.call_trace.append({"name": _name, "args": table_value(values),
                "script": vm["frame"](vm)["script"]["name"], "offset": vm["current_offset"],
                "console": table_value(state["console"])})
            return _original(vm, values, *rest)
        session.system["providers"][name] = observe
    report["cycles"] = []
    for cycle in range(args.cycles):
        row = {"before": summary(), "before_frame": session.capture(f"before_{cycle}")}
        if cycle % 2 == 0:
            # pausemenu.mjo 533/572 passes the actual Log label to buttonmenu;
            # its one-based result 3 (area id 2) dispatches history at 1331.
            tick(session, {"buttons": 2, "held_buttons": 2}, 500)
            tick(session, {"buttons": 0, "held_buttons": 0}, 50)
            settle(session, 1500, 6000)
            row["log_menu_frame"] = session.capture(f"log_menu_{cycle}")
            assert any(f["script"]["name"] == "pausemenu.mjo" for f in session.vm["frames"].values())
            area = next(a for a in state["ui_areas"].values() if a["args"][1] == 2 and visible(session, a))
            row["open_path"] = ["right", "pausemenu.mjo", "Log", 3]
            click(session, area["args"])
        else:
            row["open_path"] = open_story_history(session)
        settle(session, 2000, 6000)
        row["history"] = summary()
        row["history_frame"] = session.capture(f"history_{cycle}")
        assert state["active_ui_script"] == "history.mjo", row["open_path"]
        session.text_draws.clear()
        for _ in range(2):
            tick(session, {"buttons": 2, "held_buttons": 2}, 500)
            tick(session, {"buttons": 0, "held_buttons": 0}, 50)
            settle(session, 2000, 6000)
            if not any(f["script"]["name"] == "history.mjo" for f in session.vm["frames"].values()):
                break
        row["after"] = summary()
        row["after_frame"] = session.capture(f"after_{cycle}")
        row["return_draws"] = list(session.text_draws)
        row["same_story_text"] = row["before"]["console"]["text"] == row["after"]["console"]["text"]
        row["same_generation"] = row["before"]["generation"] == row["after"]["generation"]
        row["same_history_count"] = len(row["before"]["console"]["history"]) == len(row["after"]["console"]["history"])
        first = Image.open(row["before_frame"]["image"]).convert("RGB")
        second = Image.open(row["after_frame"]["image"]).convert("RGB")
        row["same_image"] = ImageChops.difference(first, second).getbbox() is None
        # The source's wink cursor animates with elapsed time. Exclude only
        # those real cursor sprite rectangles; compare every other pixel.
        excluded = []
        for frame in (row["before_frame"], row["after_frame"]):
            sprites = json.loads(Path(frame["image"]).with_suffix(".json").read_text(encoding="utf8"))["sprites"]
            for sprite in sprites:
                if sprite.get("animation") and (sprite.get("page_source") or "").startswith("wink_"):
                    x, y = sprite["x"], sprite["y"]
                    excluded.append((x, y, x + sprite["width"], y + sprite["height"]))
        difference = ImageChops.difference(first, second)
        draw = ImageDraw.Draw(difference)
        for x1, y1, x2, y2 in excluded:
            draw.rectangle((x1, y1, x2 - 1, y2 - 1), fill=(0, 0, 0))
        row["excluded_animated_cursor_rectangles"] = excluded
        row["remaining_pixel_difference"] = difference.getbbox()
        row["same_visible_scene_and_text"] = difference.getbbox() is None
        row["status"] = "passed" if all(row[k] for k in (
            "same_visible_scene_and_text", "same_generation", "same_story_text", "same_history_count")) else "failed"
        report["cycles"].append(row)
        write_json(folder / "report.json", report)
    report["trace"] = session.call_trace
    original_generation = state["reading_generation"]
    tick(session, {"buttons": 1, "held_buttons": 1}, 50)
    tick(session, {"buttons": 0, "held_buttons": 0}, 50)
    settle(session, 2500, 8000)
    report["can_continue_story"] = state["reading_generation"] == original_generation + 1 and bool(state["console"]["text"])
    report["continued_frame"] = session.capture("continued")
    report["status"] = "passed" if report["can_continue_story"] and all(r["status"] == "passed" for r in report["cycles"]) else "failed"
    write_json(folder / "report.json", report)
    if not args.console_source:
        write_json(ROOT / "reports/ruri_history_return.json", report)
    print(json.dumps({"status": report["status"], "generation": args.pages,
        "can_continue_story": report["can_continue_story"], "cycles": [
            {k: row[k] for k in ("status", "open_path", "remaining_pixel_difference")} for row in report["cycles"]]}))
    return int(report["status"] != "passed")


if __name__ == "__main__":
    raise SystemExit(main())
