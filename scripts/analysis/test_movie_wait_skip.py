"""Compare movie wait input against original x86 and production VM polling."""
from __future__ import annotations

import argparse
import itertools
from pathlib import Path
import struct

from audit_player_semantics import registered_providers
import original_x86
from port_common import ROOT, archive_dir, timestamp, write_json, sha256


def reference():
    # The recovered reference is shared with the isolated player checkout.
    previous = original_x86.ROOT
    for candidate in (ROOT, ROOT.parents[1] / "recovered"):
        if (candidate / "bin").is_dir():
            try:
                original_x86.ROOT = candidate
                return original_x86.Original()
            finally:
                original_x86.ROOT = previous
    raise FileNotFoundError("verified original Majiro EXE is required")


def original_case(args, buttons, keys, active):
    import unicorn
    o = reference()
    inp = o.memory(bytes(0x6000))
    context = o.memory(bytes(0x100))
    for address, value in ((0x5D1A5C, inp), (0x5D1A58, context), (0x4C7AB8, 1)):
        o.machine.mem_write(address, struct.pack("<I", value))
    for bit, offset in ((1, 0x5038), (2, 0x503C), (4, 0x5040)):
        o.machine.mem_write(inp + offset, struct.pack("<I", int(bool(buttons & bit))))
    cleared = []

    def host(uc, at, size, unused):
        sp = uc.reg_read(o.reg.UC_X86_REG_ESP)
        ret, arg = struct.unpack("<2I", o.read(sp, 8))
        value = 0
        if at == 0x47E6E0:
            value = int(active)
        elif at == 0x44BC30:
            value = int(arg in keys)
        elif at == 0x44BC80:
            cleared.append(arg)
        elif at == 0x43A770:
            value = 100
        uc.reg_write(o.reg.UC_X86_REG_EAX, value)
        uc.reg_write(o.reg.UC_X86_REG_ESP, sp + 4)
        uc.reg_write(o.reg.UC_X86_REG_EIP, ret)

    for at in (0x47E6E0, 0x44BC30, 0x44BC80, 0x43A770):
        o.machine.hook_add(unicorn.UC_HOOK_CODE, host, begin=at, end=at)
    waiting = o.syscall(0x44AFB0, args) != 0
    remaining = sum(bit * int(struct.unpack("<I", o.read(inp + offset, 4))[0] != 0)
                    for bit, offset in ((1, 0x5038), (2, 0x503C), (4, 0x5040)))
    assert cleared == ([] if waiting else [33, 34])
    assert remaining == (buttons if waiting else 0)
    return waiting


def runtime_fixture(runtime=None):
    status = {"active": True}
    events = []

    def movie(action, spec):
        events.append(action)
        if action == "status":
            return int(status["active"])
        if action == "play":
            status["active"] = True
        if action == "stop":
            status["active"] = False
        return True

    overrides = {"movie": movie, "movies": {"intro.wmv": {
        "file": "fixture/intro.wmv", "duration_ms": 10000}}, "now": lambda: 0}
    lua, _, _, system = registered_providers(overrides=overrides)
    # Exercise the packaged copy too. Its assets live outside the independent
    # audit checkout, so load them directly with the same production options.
    if runtime:
        from player_paths import player_path
        def module(name):
            path = runtime / Path(name).name if name.startswith("runtime/") else player_path(name)
            return lua.execute(path.read_text(encoding="utf8"))
        options = lua.table_from({"names": {}, "width": 1280, "height": 720,
            "config_files": {}, "config_lines": {}, "environment": {},
            "resource_names": {}, "image_metadata": {}, **overrides}, recursive=True)
        options["modules"] = module
        system = module("runtime/majiro_syscalls.lua")["new"](options)
    base = runtime or ROOT / "player/runtime"
    mod = lua.execute((base / "majiro_vm.lua").read_text(encoding="utf8"))
    ops = lua.execute((ROOT / "player/tables/opcodes.lua").read_text(encoding="utf8"))
    vm = lua.eval("""function(mod,ops,system)
      local script={name='movie-input-fixture',main=0,functions={},
        code={{0,0x191},{2,0x82c,0}}}
      local vm=mod.new{opcodes=ops,loader=function()return script end,syscall=system.invoke}
      vm:begin(script.name)
      vm.signal=function(self)self.signal_count=(self.signal_count or 0)+1;return true end
      return vm
    end""")(mod, ops, system)
    return lua, system, vm, status, events


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path)
    args = parser.parse_args()
    folder = archive_dir("movie_wait_skip")
    lua, system, vm, status, events = runtime_fixture(args.runtime)
    state, providers = system["state"], system["providers"]
    inp = state["input"]

    def call(name, values=()):
        return providers[name](vm, lua.table_from(values))

    def poll(buttons=0, keys=()):
        system["poll"](vm, lua.table_from({"buttons": buttons,
            "pressed": {key: True for key in keys}, "down": {}}, recursive=True))

    cases = []
    for arg, buttons, keys, active in itertools.product(
            ([], [0], [1], [-1]), (0, 1, 2, 4), ((), (27,), (8,), (27, 8), (13,), (17,)), (False, True)):
        expected = original_case(arg, buttons, keys, active)
        inp["buttons"], inp["pressed"], inp["down"] = 0, lua.table(), lua.table()
        vm["waiting"] = None
        call("$movie_play", ["intro.wmv"])
        call("$movie_wait", arg)
        status["active"] = active
        before = vm["signal_count"] or 0
        poll(buttons, keys)
        actual = vm["waiting"] is not None
        assert actual == expected, (arg, buttons, keys, active, expected, actual)
        assert (vm["signal_count"] or 0) == before, "text callback stole movie input"
        assert "stop" not in events, "movie_wait must leave stop to source script"
        if not actual:
            assert inp["buttons"] == 0
            assert inp["pressed"][33] is None and inp["pressed"][34] is None
        cases.append({"args": arg, "buttons": buttons, "keys": keys,
                      "active": active, "waiting": actual})

    # Exact classic Katahane call pattern: flag=0 -> completion -> stop ->
    # flag=1. Replays must each accept a fresh tap without leaking it.
    inp["buttons"], inp["pressed"] = 0, lua.table()
    vm["waiting"] = None
    call("$movie_play", ["intro.wmv"])
    call("$movie_wait", [0])
    poll(1)
    assert vm["waiting"] is not None
    status["active"] = False
    poll()
    assert vm["waiting"] is None and inp["buttons"] == 0
    call("$movie_stop")
    for replay in range(3):
        call("$movie_play", ["intro.wmv"])
        call("$movie_wait", [1])
        assert vm["waiting"] is not None, "old tap escaped into replay"
        before = vm["signal_count"] or 0
        poll(1)
        assert vm["waiting"] is None and inp["buttons"] == 0
        assert (vm["signal_count"] or 0) == before
        call("$movie_stop")
    # A replacement cannot inherit the superseded wait or stop the new movie.
    call("$movie_play", ["intro.wmv"])
    call("$movie_wait", [1])
    call("$movie_play", ["intro.wmv"])
    new_generation = state["media"]["movie"]["generation"]
    poll()
    assert vm["waiting"] is None
    assert state["media"]["movie"]["generation"] == new_generation and status["active"]
    # Explicit PSP display owners keep their source-controller policy.
    state["psp_display_owner"] = True
    call("$movie_wait", [1])
    poll(4, (27, 8))
    assert vm["waiting"] is not None
    status["active"] = False
    poll()
    assert vm["waiting"] is None
    report = {"status": "passed", "timestamp": timestamp(), "original_cases": len(cases),
              "cases": cases, "original_exe_sha256": original_x86.Original.IDENTITY,
              "original_wrapper": "0x44afb0", "production_mode": 1,
              "replays": 3, "psp_source_policy_preserved": True,
              "source_owns_stop": True, "device_decode_tested": False,
              "runtime": str(args.runtime or ROOT / "player/runtime"),
              "sources": {name: sha256(ROOT / name) for name in (
                  "player/runtime/majiro_media.lua", "player/runtime/majiro_syscalls.lua",
                  "scripts/analysis/test_movie_wait_skip.py")}}
    write_json(folder / "20261209_movie_wait_skip.json", report)
    write_json(ROOT / "reports/movie_wait_skip_tests.json", report)
    print(f"movie wait: {len(cases)} original production cases, 3 replays, generation and PSP ownership passed")


if __name__ == "__main__":
    main()
