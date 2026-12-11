"""Replay real Ruri title hover/click source through production tick publication."""
from pathlib import Path
import json
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, timestamp, write_json
from ruri_source_session import RuriSession
from test_transaction_publication import native_present_checks, source_boundary_checks

BASE = ROOT / "archive/2026-12/20261203_render_followup"


class Replay(RuriSession):
    def __init__(self, boot_source, vm_source=None):
        self.vm_source = vm_source
        self.frames = []
        self.source_events = []
        self.tick_number = 0
        self.run_limit = None
        super().__init__()
        self.vm["stats_enabled"] = False
        self.vm["trace_limit"] = 0
        self.vm["before_instruction"] = None
        self.begin()
        self.bind_tick(boot_source)
        for name in ("$sprite_create", "$sprite_release", "$sprite_move", "$sprite_alfa_define", "$invalidate_disable", "$invalidate_enable", "$draw_wait"):
            original = self.system["providers"][name]

            def observe(owner, args, *rest, _name=name, _original=original):
                frame = owner["frame"](owner)
                row = {"name": _name, "script": frame["script"]["name"], "offset": owner["current_offset"],
                       "steps": owner["steps"], "tick": self.tick_number,
                       "depth_before": self.system["state"]["invalidate_depth"]}
                reply = _original(owner, args, *rest)
                row["depth_after"] = self.system["state"]["invalidate_depth"]
                self.source_events.append(row)
                return reply
            self.system["providers"][name] = observe

    def module(self, name):
        if name == "runtime/majiro_vm.lua" and self.vm_source is not None:
            return self.lua.execute(self.vm_source)
        return super().module(name)

    def bind_tick(self, source):
        helpers = source[source.index("local tick_serial=0"):source.index("vm:begin('start.mjo')")]
        tick = source[source.index("function PLAYER_TICK("):source.index("\nfunction PLAYER_SHUTDOWN")]
        self.lua.globals()["REPLAY_VM"] = self.vm
        self.lua.globals()["REPLAY_SYSTEM"] = self.system
        self.lua.globals()["REPLAY_OPTIONS"] = self.options
        self.lua.globals()["REPLAY_GRAPHICS"] = self.present
        prefix = r'''
          local vm,system,options=REPLAY_VM,REPLAY_SYSTEM,REPLAY_OPTIONS
          local configuration={environment={}}
          local clock,last_font_quality,last_present_reply=0,nil,nil
          local budget_clock=function()return 0 end
          local tick_budget_seconds,tick_hard_budget_seconds=0.010,0.032
          local submitted_frames,last_flush=0,0
          local last_invalidation_state
          local section_cache_limit=12
          local save_maintenance={step=function()end}
          local complete_presents=function()end
          local record_present=function(generation)system.presented(generation)end
          local update_online,update_instruction_hook=function()end,function()end
          HOST={graphics=REPLAY_GRAPHICS,service=function()return true end}
          local original_run=vm.run
          vm.run=function(self,budget,...)
            if REPLAY_RUN_LIMIT then budget=REPLAY_RUN_LIMIT end
            return original_run(self,budget,...)
          end
        '''
        self.lua.execute(prefix + helpers + tick)

    def present(self, request):
        state = self.system["state"]
        self.frames.append({"tick": self.tick_number, "steps": self.vm["steps"], "depth": state["invalidate_depth"],
            "host_budget_exhausted": bool(self.vm["host_budget_exhausted"]),
            "sprite_ids": sorted(int(key) for key in state["sprites"].keys()),
            "button_sprites": [{"id": key, "x": value["x"], "y": value["y"], "anti": value["anti"]}
                               for key, value in state["sprites"].items() if value["source_script"] == "buttonmenu.mjo"],
            "request": request})
        return self.graphics(request)

    def advance(self, event=None, limit=None):
        self.tick_number += 1
        self.lua.globals()["REPLAY_RUN_LIMIT"] = limit
        self.lua.globals()["PLAYER_TICK"](self.clock["ms"], self.lua.table_from(event or {"buttons": 0, "held_buttons": 0}))
        self.clock["ms"] += 16

    def title(self):
        for _ in range(6000):
            self.advance()
            if self.system["state"]["ui_waiting"]:
                return self.summary()
        raise AssertionError("Ruri source title was not reached")


def main():
    current = (ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8")
    baseline = BASE / "before/player/runtime/player_boot.lua"
    old_vm = BASE / "before/player/runtime/majiro_vm.lua"
    calibration = Replay(current)
    title = calibration.title()
    # Public pointer input activates the real title's buttonmenu callbacks.
    calibration.source_events.clear()
    began = calibration.vm["steps"]
    calibration.advance({"x": 172, "y": 242, "buttons": 0, "held_buttons": 0})
    candidates = [row for row in calibration.source_events if row["name"] == "$sprite_move" and row["script"] == "buttonmenu.mjo" and row["offset"] == 1411]
    assert candidates, calibration.source_events
    cut = candidates[0]["steps"] - began
    assert cut > 0
    rows = {}
    for variant in (("before", "after") if baseline.is_file() and old_vm.is_file() else ("after",)):
        session = Replay(baseline.read_text(encoding="utf8") if variant == "before" else current,
                         old_vm.read_text(encoding="utf8") if variant == "before" else None)
        session.title()
        frames_before = len(session.frames)
        source_before = len(session.source_events)
        sprites_before = sorted(int(key) for key in session.system["state"]["sprites"].keys())
        initial_steps = session.vm["steps"]
        session.advance({"x": 172, "y": 242, "buttons": 0, "held_buttons": 0}, limit=cut)
        sliced_frames = session.frames[frames_before:]
        sliced_events = session.source_events[source_before:]
        partial_sprites = sorted(int(key) for key in session.system["state"]["sprites"].keys())
        after_slice_offset = session.vm["current_offset"]
        slice_flag = bool(session.vm["host_budget_exhausted"])
        dirty_held = bool(session.system["state"]["dirty"])
        session.advance({"x": 172, "y": 242, "buttons": 0, "held_buttons": 0})
        completed_frames = session.frames[frames_before + len(sliced_frames):]
        rows[variant] = {"legal_start_and_public_pointer_input": True, "source_instructions_patched": False,
            "native_pixels": False, "render_scope": "production retained sprite collection and presentview rows; metadata graphics transport",
            "host_instruction_slice_injected": True,
            "source_slice_steps": cut, "executed_steps": session.vm["steps"] - initial_steps,
            "slice_offset": after_slice_offset, "host_budget_exhausted": slice_flag,
            "source_events_at_slice": sliced_events, "sprites_before": sprites_before,
            "sprites_at_slice": partial_sprites, "dirty_preserved_after_slice": dirty_held,
            "wrong_submissions_at_host_slice": len(sliced_frames), "slice_frames": sliced_frames,
            "completed_next_tick_frames": len(completed_frames), "completed_frames": completed_frames}
    assert rows["after"]["wrong_submissions_at_host_slice"] == 0
    assert rows["after"]["dirty_preserved_after_slice"]
    assert rows["after"]["completed_next_tick_frames"] >= 1
    if "before" in rows:
        assert rows["before"]["wrong_submissions_at_host_slice"] >= 1
        intermediate = rows["before"]["slice_frames"][0]
        finished = rows["before"]["completed_frames"][0]
        assert intermediate["request"] != finished["request"]
        assert intermediate["button_sprites"][0]["anti"] == 0
        assert finished["button_sprites"][0]["anti"] == 192
    from lupa.lua51 import LuaRuntime
    from lupa.luajit21 import LuaRuntime as Jit
    report = {"status": "passed", "timestamp": timestamp(), "game": "RURINOKASANE",
        "baseline_available": "before" in rows, "device_accessed": False,
        "title": title, "calibration_move": candidates[0], "source_replay": rows,
        "native_present_gate": {"lua51": native_present_checks(LuaRuntime), "luajit21": native_present_checks(Jit)},
        "source_boundary_checks": {"lua51": source_boundary_checks(LuaRuntime), "luajit21": source_boundary_checks(Jit)}}
    folder = BASE / "ruri_transaction_replay"
    folder.mkdir(parents=True, exist_ok=True)
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/rurinokasane_transaction_flicker.json", report)
    print(json.dumps(report, ensure_ascii=True))


if __name__ == "__main__":
    main()
