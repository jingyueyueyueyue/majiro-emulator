"""Deterministic work counts for idle scheduling, skip and checkpoint restore."""
from __future__ import annotations

import argparse
from importlib import import_module
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT
from player_paths import player_path
import test_emulator_host_restore as host_fixture


CONSOLE_DIGEST = "1ce312f5bd1c69e18b919192b698682cfc703866f415b630fc5a05f56d2bdcee"


def source_at(revision, name):
    if revision is None:
        return (ROOT / name).read_text(encoding="utf8")
    command = ["git", "show", f"{revision}:{name}"]
    return subprocess.check_output(command, cwd=ROOT).decode("utf8")


def lua_module(lua, name):
    return lua.execute(player_path(name).read_text(encoding="utf8"))


def make_system(lua, source, clock):
    options = lua.table_from({
        "names": lua_module(lua, "resources/scripts/syscall_names.lua"),
        "width": 1280,
        "height": 720,
        "modules": lambda name: lua_module(lua, name),
        "source_identity": "p2-work-fixture",
        "now": lambda: clock.__setitem__("reads", clock["reads"] + 1) or clock["ms"],
        "event_driven_console": True,
        "stats_enabled": False,
    })
    for key in ("config_files", "config_lines", "environment", "resource_names",
                "image_metadata", "movies"):
        options[key] = lua.table()
    return lua.execute(source)["new"](options)


def scheduler_checks(kind, source, optimized):
    lua = import_module("lupa." + kind).LuaRuntime(unpack_returned_tuples=True)
    clock = {"ms": 100, "reads": 0}
    system = make_system(lua, source, clock)
    script = lua.table_from({
        "name": "console.mjo", "source_sha256": CONSOLE_DIGEST, "main": 0xA8D0,
        "functions": [[55, 100]],
        "code": [[100, 0x82C, 100], [0xA8D0, 0x191], [0xA8D2, 0x82C, 0xA8D0]],
    }, recursive=True)
    vm_module = lua_module(lua, "runtime/majiro_vm.lua")
    vm = vm_module["new"](lua.table_from({
        "opcodes": lua_module(lua, "resources/scripts/opcodes.lua"),
        "loader": lambda name: script,
        "syscall": system["invoke"],
        "wall_deadline": system["wall_deadline"],
    }))
    vm["begin"](vm, script["name"])
    state = system["state"]
    skip_calls = [0]
    original_skip = system["providers"]["$is_fast_mode"]

    def counted_skip(owner, args):
        skip_calls[0] += 1
        return original_skip(owner, args)

    system["providers"]["$is_fast_mode"] = counted_skip

    def waiting(until=105):
        vm["waiting"] = lua.table_from({
            "kind": "time", "until_ms": until, "fast_interrupt": True,
        })

    def normal():
        state["reading_wait"] = True
        state["dirty"] = False
        state["animation_active"] = False
        state["present_requested"] = 0
        state["present_completed"] = 0
        for field in ("auto_mode", "fast_mode", "fast_read_mode", "ultra_fast_mode"):
            state["settings"][field] = False
        state["input"]["down"][17] = None
        vm["frame"](vm)["script"]["source_sha256"] = CONSOLE_DIGEST

    def next_delay():
        value = system["next_wake"](vm)
        return value[0] if isinstance(value, tuple) else value

    normal()
    waiting()
    clock["reads"] = 0
    assert next_delay() == 50
    first_wake_reads = clock["reads"]

    clock["reads"] = 0
    skip_calls[0] = 0
    for _ in range(8):
        system["poll"](vm, lua.table())
        assert vm["waiting"] is not None
    idle_poll_reads = clock["reads"]
    idle_skip_calls = skip_calls[0]

    guards = ("auto", "fast", "fast_read", "ultra", "hold", "dirty",
              "animation", "pending_present", "unreviewed")
    guard_delays = {}
    for guard in guards:
        normal()
        waiting()
        if guard == "auto":
            state["settings"]["auto_mode"] = True
        elif guard == "fast":
            state["settings"]["fast_mode"] = True
        elif guard == "fast_read":
            state["settings"]["fast_read_mode"] = True
        elif guard == "ultra":
            state["settings"]["ultra_fast_mode"] = True
        elif guard == "hold":
            state["input"]["down"][17] = True
        elif guard == "dirty":
            state["dirty"] = True
        elif guard == "animation":
            state["animation_active"] = True
        elif guard == "pending_present":
            state["present_requested"] = 1
        else:
            vm["frame"](vm)["script"]["source_sha256"] = "unreviewed"
        guard_delays[guard] = next_delay()
        assert guard_delays[guard] == 5, (guard, guard_delays[guard])

    skip_query_counts = {}
    for label, read, hold, force in (
            ("unread", False, False, False), ("read", True, False, False),
            ("held_unread", False, True, False), ("held_read", True, True, False),
            ("forced_unread", False, False, True)):
        normal()
        waiting()
        state["current_text_read"] = read
        if hold:
            state["input"]["down"][17] = True
        elif force:
            state["settings"]["fast_mode"] = True
        else:
            state["settings"]["fast_read_mode"] = True
        skip_calls[0] = 0
        system["poll"](vm, lua.table())
        assert (vm["waiting"] is None) == (read or force), label
        skip_query_counts[label] = skip_calls[0]

    normal()
    waiting()
    assert next_delay() == 50
    skip_calls[0] = 0
    system["poll"](vm, lua.table_from({"buttons": 1}))
    assert vm["waiting"] is None
    skip_query_counts["input_wake"] = skip_calls[0]

    state["reading_wait"] = False
    virtual_delays = []
    for factor, expected in ((2, 5), (0, 100), (1, 10)):
        system["providers"]["$time_accera"](vm, lua.table_from([factor]))
        waiting(110)
        virtual_delays.append(next_delay())
        assert virtual_delays[-1] == expected, (factor, virtual_delays[-1])

    normal()
    vm["waiting"] = None
    child = vm["spawn"](vm, 55, lua.table(), False)
    vm["threads"][child]["waiting"] = lua.table_from({"kind": "time", "until_ms": 107})
    waiting(105)
    clock["reads"] = 0
    assert next_delay() == 7
    background_wake_reads = clock["reads"]

    result = {
        "first_idle_wake_clock_reads": first_wake_reads,
        "idle_polls": 8,
        "idle_poll_clock_reads": idle_poll_reads,
        "idle_skip_queries": idle_skip_calls,
        "skip_queries_by_case": skip_query_counts,
        "background_wake_clock_reads": background_wake_reads,
        "guard_delays": guard_delays,
        "accelerated_stopped_normal_timer_delays": virtual_delays,
        "background_delay": 7,
        "input_wake_released": True,
    }
    if optimized:
        assert first_wake_reads == 1
        assert idle_poll_reads == 8 and idle_skip_calls == 8
        assert background_wake_reads == 1
        assert all(value == 1 for value in skip_query_counts.values())
    return result


class SourceOverride:
    def __init__(self, source):
        self.source = source

    def read_text(self, encoding="utf8"):
        return self.source


def restore_checks(kind, source, with_audio, optimized):
    anchor = "visited[value]=true"
    assert source.count(anchor) == 1
    source = source.replace(anchor, anchor + ";RESTORE_VISITS=RESTORE_VISITS+1", 1)
    original_path = host_fixture.player_path
    original_lua = host_fixture.create_lua

    def overridden_path(name):
        if name == "runtime/majiro_save.lua":
            return SourceOverride(source)
        return original_path(name)

    host_fixture.player_path = overridden_path
    host_fixture.create_lua = lambda: import_module("lupa." + kind).LuaRuntime(
        unpack_returned_tuples=True)
    try:
        lua, module, system, vm, store, transport, script = host_fixture.fixture()
    finally:
        host_fixture.player_path = original_path
        host_fixture.create_lua = original_lua
    lua.globals()["RESTORE_VISITS"] = 0
    lua.globals()["VM"] = vm
    lua.execute("""
      for i=1,48 do VM.globals[1][i]={[7]={[3]=i}} end
      VM.globals[1][123]=456
    """)
    providers = system["providers"]
    empty = lua.table()
    if with_audio:
        lua.globals()["STATE"] = system["state"]
        lua.execute("""
          STATE.media.generation=7
          STATE.media.channels.music={id='music',file='music.ogg',
            generation=7,duration_ms=10000,started=0,loop=true,volume=700}
          VM.waiting={kind='audio',channel='music',generation=7}
          VM:frame().on_return={kind='event_return',depth=1,
            waiting={kind='audio',channel='music',generation=7}}
        """)
    providers["$save_point"](vm, empty)
    assert providers["$do_save"](vm, lua.table_from([101])) == 0
    assert providers["$do_extsave"](vm, empty) == 0
    initial_document = transport["document"]
    if with_audio:
        system["state"]["media"]["generation"] = 90
    codec = module("runtime/majiro_codec.lua")
    visits = []

    def load(kind_of_load):
        vm["globals"][1][123] = 999
        lua.globals()["RESTORE_VISITS"] = 0
        if kind_of_load == "local":
            providers["$do_load"](vm, lua.table_from([101]))
        else:
            providers["$do_extload"](vm, empty)
        assert vm["globals"][1][123] == 456
        assert vm["globals"][1][48][7][3] == 48
        assert system["saves"]["stats"]()["checkpoint"]
        if with_audio:
            generation = system["state"]["media"]["channels"]["music"]["generation"]
            assert generation > 7
            assert vm["waiting"]["generation"] == generation
            assert vm["frame"](vm)["on_return"]["waiting"]["generation"] == generation
        visits.append(lua.globals()["RESTORE_VISITS"])

    load("local")
    transport["document"] = initial_document
    load("external_schema_2")
    assert providers["$do_extsave"](vm, empty) == 0
    document = codec["decode"](transport["document"])
    document["schema"] = 1
    transport["document"] = codec["encode"](document)
    load("external_schema_1")
    if not with_audio and optimized:
        assert visits == [0, 0, 0], visits
    if with_audio:
        assert all(value > 0 for value in visits), visits
    return {"visits_per_local_external2_external1_load": visits,
            "audio_waits_rebound": with_audio,
            "legacy_external_schema_1_loaded": True,
            "checkpoint_values_restored": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-revision", help="optional read-only Git revision for A/B counts")
    args = parser.parse_args()
    variants = {"after": None}
    if args.baseline_revision:
        variants["before"] = args.baseline_revision
    report = {"status": "passed", "device_accessed": False, "runtimes": {}}
    for kind in ("lua51", "luajit21"):
        rows = {}
        for label, revision in variants.items():
            syscall_source = source_at(revision, "player/runtime/majiro_syscalls.lua")
            save_source = source_at(revision, "player/runtime/majiro_save.lua")
            optimized = label == "after"
            rows[label] = {
                "scheduler": scheduler_checks(kind, syscall_source, optimized),
                "static_restore": restore_checks(kind, save_source, False, optimized),
                "audio_restore": restore_checks(kind, save_source, True, optimized),
            }
        if "before" in rows:
            before, after = rows["before"], rows["after"]
            for field in ("first_idle_wake_clock_reads", "idle_poll_clock_reads",
                          "idle_skip_queries", "background_wake_clock_reads"):
                assert before["scheduler"][field] > after["scheduler"][field], field
            for case, count in after["scheduler"]["skip_queries_by_case"].items():
                assert before["scheduler"]["skip_queries_by_case"][case] > count, case
            assert all(value > 0 for value in
                       before["static_restore"]["visits_per_local_external2_external1_load"])
            assert before["audio_restore"]["visits_per_local_external2_external1_load"] == \
                   after["audio_restore"]["visits_per_local_external2_external1_load"]
        report["runtimes"][kind] = rows
    print(json.dumps(report, ensure_ascii=True, indent=2))
    return report


if __name__ == "__main__":
    main()
