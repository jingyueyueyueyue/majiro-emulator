"""Read-only original RURINOKASANE source session with replaceable graphics.

Uses the deployed predecoded script catalogue and the current production Lua VM
and syscall providers. It does not compute source hashes, use player saves,
change instruction pointers, patch source bytecode or write game resources.
"""
from collections import Counter
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from lua_bridge import create_lua, table_value
from port_common import ROOT

GAME = Path("D:/MajiroWorkspace/games/MajiroGames/RURINOKASANE")


class RuriSession:
    def __init__(self, graphics=None, overrides=None):
        self.lua = create_lua()
        self.clock = self.lua.table_from({"ms": 0})
        self.script_root = GAME / "player-data/scripts"
        self.catalogue = self.data("catalogue")
        self.paths = {name.casefold(): row["id"] for name, row in self.catalogue["scripts"].items()}
        self.image_metadata = self.data("image_metadata")
        self.images = self.data("image_catalogue")
        self.audio = self.data("audio_catalogue")
        self.image_names = {name.casefold(): name for name in self.images.keys()}
        self.audio_names = {name.casefold(): name for name in self.audio.keys()}
        self.requests = []
        self.counts = Counter()
        self.callbacks = graphics
        options = {"names": self.data("syscall_names"), "width": 1280, "height": 720,
                   "modules": self.module, "source_identity": "ruri-source-visual-replay",
                   "now": lambda: self.clock["ms"], "config_files": self.data("config_files"),
                   "config_lines": self.data("config_lines"), "environment": self.data("environment"),
                   "resource_names": self.data("resource_names"), "image_metadata": self.image_metadata,
                   "asset": self.asset, "media_asset": self.media_asset, "graphics": self.graphics,
                   "audio": self.audio_action, "movies": self.lua.table(),
                   "movie": lambda action, spec: 0 if action == "status" else True,
                   "cp932": lambda text: text.encode("cp932"), "font_face": "Source Han Sans SC",
                   "font_dialog": lambda face, proportional: face,
                   "screen_mode": lambda value: value, "screen_fit": lambda *args: True,
                   "resize_window": lambda *args: True, "change_cursor": lambda *args: True,
                   "load_font": lambda *args: True, "archive_control": lambda *args: 0,
                   "stats_enabled": True}
        # Source menus flush system preferences on entry. Keep those writes in
        # memory; the trace never opens or changes the player's save directory.
        options["store"] = self.lua.eval("""function(codec,identity)
          local index={schema=1,identity=identity,slots={}}
          local objects={}
          local serial=0
          return {load_index=function()return codec.clone(index)end,
            commit=function(self,value)index=codec.clone(value)end,
            put=function(self,value)serial=serial+1;local key='object'..serial;objects[key]=value;return key end,
            get=function(self,key)return objects[key]end,
            object_key=function(self,key)return key end,collect=function()end,
            plan_commit=function()return{}end,exists=function()return false end,
            path=function(name)return 'trace-memory://'..name end,
            accepts_identity=function(self,value)return value==identity end}
        end""")(self.module("runtime/majiro_codec.lua"), options["source_identity"])
        options.update(overrides or {})
        self.options = self.lua.table_from(options)
        self.system = self.module("runtime/majiro_syscalls.lua")["new"](self.options)
        vm_options = self.lua.table_from({"loader": self.source, "opcodes": self.data("opcodes"),
                                        "syscall": self.system["invoke"], "restart_on_return": True})
        for name in ("persistent_changed", "script_loaded", "after_init", "resume_action", "wall_deadline", "line_changed"):
            vm_options[name] = self.system[name]
        vm_options["string_ops"] = self.system["strings"]
        vm_options["text_ops"] = self.system["text"]
        vm_options["transaction_active"] = self.lua.eval("function(state)return function()return (state.invalidate_depth or 0)>0 end end")(self.system["state"])
        self.vm = self.module("runtime/majiro_vm.lua")["new"](vm_options)

    def data(self, name):
        return self.lua.execute((self.script_root / (name + ".lua")).read_text(encoding="utf8"))

    def module(self, name):
        if name == "scripts/tile_ai.lua":
            path = ROOT / "player/tables/tile_ai.lua"
        elif name.startswith("runtime/"):
            path = ROOT / "player" / name
        elif name.startswith("resources/scripts/"):
            path = self.script_root / Path(name).name
        elif name.startswith("scripts/"):
            path = ROOT / "resources" / name
        else:
            path = ROOT / name
        return self.lua.execute(path.read_text(encoding="utf8"))

    def source(self, name):
        return self.data(self.paths[name.casefold()])

    def asset(self, name, alpha=False):
        normalized = name.replace("\\", "/").casefold()
        for candidate in (normalized, normalized + ".rct", normalized + ".rc8", normalized + ".png"):
            if candidate in self.image_names:
                return self.images[self.image_names[candidate]]
        raise ValueError("Ruri source image not in deployed catalogue: " + name)

    def media_asset(self, name):
        normalized = name.casefold()
        for candidate in (normalized, normalized + ".ogg", normalized + ".wav", normalized + ".wma"):
            if candidate in self.audio_names:
                return self.audio[self.audio_names[candidate]]
        raise ValueError("Ruri source audio not in deployed catalogue: " + name)

    def audio_action(self, action, spec):
        if action == "playing":
            return bool(spec["loop"] or self.clock["ms"] < (spec["started"] or 0) + (spec["duration_ms"] or 0))
        if action == "completed":
            return self.clock["ms"] >= (spec["started"] or 0) + (spec["duration_ms"] or 0)
        return True

    def graphics(self, request):
        operation = request.split(None, 1)[0]
        self.counts[operation] += 1
        script = None
        if hasattr(self, "vm") and self.vm["frames"] and len(self.vm["frames"]):
            script = self.vm["frame"](self.vm)["script"]["name"]
        self.requests.append({"request": request, "clock": self.clock["ms"], "script": script})
        if self.callbacks:
            return self.callbacks(request)
        if operation == "batch":
            raw = request.encode("utf8");at = raw.index(b"\n") + 1
            while at < len(raw):
                end = raw.index(b"\n", at);size = int(raw[at:end]);at = end + 1
                self.graphics(raw[at:at + size].decode("utf8"));at += size
        if operation in ("glyphs", "text"):
            lines = request.split("\n");values = lines[0].split();height = int(values[4])
            width = sum(map(int, lines[2].split())) if operation == "glyphs" else max(1, len(lines[-1]) * height // 2)
            return "OK " + str(max(1, width)) + " " + str(height)
        if operation == "pixel":
            return "OK 0 0 0 255"
        return "OK"

    def begin(self, name="start.mjo"):
        self.vm["begin"](self.vm, name)

    def tick(self, event=None, instructions=30000, milliseconds=16):
        self.system["poll"](self.vm, self.lua.table_from(event or {"buttons": 0, "held_buttons": 0}))
        status = self.vm["run"](self.vm, instructions)
        self.system["sprites"]["update"]()
        state = self.system["state"]
        if state["frontbuffer"] and state["invalidate"] and state["dirty"]:
            self.graphics(self.system["screen"]["present"](state["frontbuffer"], "screen",
                          self.system["sprites"]["present_rows"](state["frontbuffer"])))
            state["dirty"] = False
        self.clock["ms"] += milliseconds
        return status

    def summary(self):
        state = self.system["state"]
        return {"steps": self.vm["steps"], "status": self.vm["status"], "simulated_ms": self.clock["ms"],
                "problem": table_value(self.vm["problem"]) if self.vm["problem"] else None,
                "ui_waiting": bool(state["ui_waiting"]), "reading_wait": bool(state["reading_wait"]),
                "invalidate_depth": state["invalidate_depth"], "frontbuffer": state["frontbuffer"],
                "areas": table_value(state["ui_areas"]), "loaded_scripts": sorted(self.vm["scripts"].keys()),
                "graphics_operations": dict(self.counts)}
