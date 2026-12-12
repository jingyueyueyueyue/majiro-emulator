"""Guard P0 readmarks, opt-in counters and real boot time slicing; optional A/B timings."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import statistics
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from player_paths import player_path


def make_system(lua, source, stats=None):
    def module(name):
        return lua.execute(player_path(name).read_text(encoding="utf8"))

    options = lua.table_from({
        "names": module("resources/scripts/syscall_names.lua"),
        "width": 1280, "height": 720, "modules": module,
        "source_identity": "p0-readmark-fixture", "now": lambda: 0,
    })
    for key in ("config_files", "config_lines", "environment", "resource_names",
                "image_metadata", "movies"):
        options[key] = lua.table()
    if stats is not None:
        options["stats_enabled"] = stats
    system = lua.execute(source)["new"](options)
    return system


READMARK_CHECKS = r'''
local state=SYSTEM.state
local vm={thread_id=1,frames={{}},threads={[1]={}}}
local script={name='same.mjo',source_sha256=string.rep('a',64),line_count=100}
local frame={script=script,line=7}
local key=script.source_sha256..':7'
state.persist_dirty=false
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==false and state.progress.lines[key]==true and state.persist_dirty)
state.persist_dirty=false
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==true and not state.persist_dirty,'seen line dirtied profile')
-- A replaced checkpoint/profile and explicit changes must bypass cached read status.
state.progress={pictures={},read={},lines={},scripts={}}
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==false and state.progress.lines[key] and state.persist_dirty)
state.progress.lines[key]=false;state.persist_dirty=false
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==false and state.persist_dirty)
-- A different script object with the same digest shares the persisted readmark.
frame.script={name='renamed.mjo',source_sha256=script.source_sha256,line_count=100}
state.persist_dirty=false;SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==true and not state.persist_dirty)
-- Same filename, different source: never share read status.
frame.script={name='same.mjo',source_sha256=string.rep('b',64),line_count=100}
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==false and state.progress.lines[string.rep('b',64)..':7'])
-- Hashless scripts retain their existing filename-based persisted representation.
frame.script={name='hashless.mjo',line_count=3};frame.line=0
SYSTEM.line_changed(vm,frame)
assert(state.progress.lines['hashless.mjo:0'])
-- Independent and child contexts cannot alter the main context's bitmap/state.
for _,id in ipairs{2,3}do
  vm.thread_id=id;vm.threads[id]={parent=id==3 and 1 or nil}
  state.current_line_read=true;state.persist_dirty=false;frame.line=id
  SYSTEM.line_changed(vm,frame)
  assert(state.current_line_read==true and not state.persist_dirty)
  assert(state.progress.lines['hashless.mjo:'..id]==nil)
end
vm.thread_id=1
frame.script={name='no-lines.mjo',line_count=0}
SYSTEM.line_changed(vm,frame)
assert(state.current_line_read==false)
-- Serializing the profile exports only the old stable string->boolean keys.
local encoded=CODEC.encode(state.progress)
local decoded=CODEC.decode(encoded)
for name,value in pairs(decoded.lines)do assert(type(name)=='string'and type(value)=='boolean')end
RESTORED_PROGRESS=decoded
return 11
'''


DISPATCH_CHECKS = r'''
local vm={status='running',fail=function(self,why)error(why,0)end,
  float=function(self,value)return value end}
local named={}
for hash,name in pairs(SYSTEM.state.names)do named[name]=hash end
for i=1,3 do
  local value,deferred,kind=SYSTEM.invoke(vm,named['$cos%'],{0},true)
  assert(value==1 and deferred==nil and kind==1,'named real result type changed')
  value,deferred,kind=SYSTEM.invoke(vm,named['$abs'],{-7},true)
  assert(value==7 and deferred==nil and kind==nil,'named integer result changed')
  SYSTEM.state.current_line_read=i%2==0
  value,deferred,kind=SYSTEM.invoke(vm,0xf6416e87,{},true)
  assert(value==(i%2==0 and 1 or 0)and deferred==nil and kind==nil,
    'cached unnamed callback retained stale state or changed result type')
end
local ok,why=pcall(SYSTEM.invoke,vm,0xdeadbeef,{},true)
assert(not ok and why=='unimplemented syscall deadbeef ? argc=0','unknown syscall diagnostic changed')
ok,why=pcall(SYSTEM.invoke,vm,0xf6416e87,{1},true)
assert(not ok and why:sub(1,18)=='syscall f6416e87: ','provider error lost its native label')
return 5
'''


DISPATCH_DYNAMIC_CHECKS = r'''
local vm={status='running',fail=function(self,why)error(why,0)end}
local original=SYSTEM.providers[0xf6416e87]
SYSTEM.invoke(vm,0xf6416e87,{},true)
SYSTEM.providers[0xf6416e87]=function()return 109 end
assert(SYSTEM.invoke(vm,0xf6416e87,{},true)==109,'cached native provider hid a replacement')
SYSTEM.providers[0xf6416e87]=original
SYSTEM.state.current_line_read=false
assert(SYSTEM.invoke(vm,0xf6416e87,{},true)==0,'native provider restore was not observed')
local hash
for key,name in pairs(SYSTEM.state.names)do if name=='$abs'then hash=key;break end end
SYSTEM.invoke(vm,hash,{-7},true)
original=SYSTEM.providers['$abs']
SYSTEM.providers['$abs']=function()return 29 end
assert(SYSTEM.invoke(vm,hash,{-7},true)==29,'cached named provider hid a replacement')
SYSTEM.providers['$abs']=original
local ok=pcall(SYSTEM.invoke,vm,0xdeadbeef,{},true)
assert(not ok)
SYSTEM.providers[0xdeadbeef]=function()return 31 end
assert(SYSTEM.invoke(vm,0xdeadbeef,{},true)==31,'cached missing provider hid a late registration')
SYSTEM.providers[0xdeadbeef]=nil
return 4
'''


BOOT_STUBS = {
    "runtime/player_configuration.lua": "return {make=function()return {identity=string.rep('c',64),width=1280,height=720,environment={}}end}",
    "runtime/majiro_text_resources.lua": """return {new=function()return {
      preflight=function()end,identity=function(value)return value end,
      apply=function(script)return script end}end}""",
    "runtime/majiro_store.lua": """return {new=function()return {
      load_index=function()return {profile={}}end,load_profile=function()return {}end}end}""",
    "runtime/majiro_save_compatibility.lua": """return {new=function()return {
      recover=function()return {recovered=0,rejected=0,conflicts=0}end,
      accepts=function()return true end}end}""",
    "runtime/majiro_translation.lua": "return {display_bytes=function(text)return text end}",
    "runtime/majiro_syscalls.lua": """return {new=function(options)
      BOOT_OPTIONS=options
      return {state={settings={},present_requested=0,present_completed=0},
        invoke=function()error('unexpected syscall in boot budget fixture')end,
        poll=function()end,dialogs={active=function()return false end},
        sprites={update=function()end},next_wake=function()return 1 end,
        saves={flush=function()end,maintenance_step=function()end}}end}""",
    "runtime/majiro_vm.lua": """local VM=REAL_VM
      return {new=function(options)BOOT_VM=VM.new(options);return BOOT_VM end}""",
}


def boot_checks(runtime):
    results = []
    boot_source = (ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8")
    for native_clock in (True, False):
        lua = runtime(unpack_returned_tuples=True)
        lua.globals()["REAL_VM"] = lua.execute((ROOT / "player/runtime/majiro_vm.lua").read_text(encoding="utf8"))

        def asset(name):
            if name in BOOT_STUBS:
                return BOOT_STUBS[name]
            if name.startswith("scripts/"):
                return (ROOT / "player/tables" / Path(name).name).read_text(encoding="utf8")
            return player_path(name).read_text(encoding="utf8")

        lua.globals()["ASSET"] = asset
        lua.execute("""
          local calls=0
          function BUDGET_CLOCK()calls=calls+1;return calls*0.004 end
          HOST={asset_text=ASSET,set_text_identity=function()end,
            script=function(name)return {name=name,main=0,functions={},code={{0,0x82c,0}}}end}
        """)
        if native_clock:
            lua.execute("HOST.monotonic_seconds=BUDGET_CLOCK;os.clock=function()error('CPU clock used despite native monotonic clock')end")
        else:
            lua.execute("os.clock=BUDGET_CLOCK")
        lua.execute(boot_source)
        result = lua.execute("""
          assert(BOOT_OPTIONS.stats_enabled==false,'production syscall counters enabled')
          PLAYER_TICK(900000000,{})
          local first=BOOT_VM.steps
          assert(first>0 and first<256 and BOOT_VM.host_budget_exhausted)
          assert(BOOT_VM:frame().script.code[BOOT_VM:frame().index][1]==0)
          PLAYER_TICK(-900000000,{})
          assert(BOOT_VM.steps>first and BOOT_VM.steps<first+256)
          assert(BOOT_VM.host_budget_exhausted and BOOT_VM.status=='running')
          return first,BOOT_VM.steps-first
        """)
        results.append({"native_monotonic_clock": native_clock, "first_tick_steps": result[0],
                        "second_tick_steps": result[1], "cached_game_clock_independent": True})
    return results


BENCHMARK = r'''
function measure_readmarks(system,count,period,reset_dirty)
  local script={name='bench.mjo',source_sha256=string.rep('d',64),line_count=period}
  local vm={thread_id=1,frames={{}},threads={[1]={}}}
  local frame={script=script,line=0}
  local marked=0
  for i=1,count do
    frame.line=i%period
    if reset_dirty then system.state.persist_dirty=false end
    system.line_changed(vm,frame)
    if reset_dirty and system.state.persist_dirty then marked=marked+1 end
  end
  return marked,system.state.progress
end
function measure_calls(system,count)
  local vm={fail=function(self,why)error(why)end}
  local hash
  for key,name in pairs(system.state.names)do if name=='$rand'then hash=key;break end end
  assert(hash,'rand fixture hash missing')
  local args={1000}
  local checksum=0
  for i=1,count do checksum=checksum+system.invoke(vm,hash,args,true)end
  return checksum,system.state.random_seed
end
'''


def benchmark(runtime, before, after):
    loops, repeats = 300000, 5
    timings = {case: {variant: [] for variant in ("before", "after")}
               for case in ("line_callbacks", "syscall_counters")}
    syscall_results = {}
    fixtures = {}
    for variant, source in (("before", before), ("after", after)):
        for case in timings:
            lua = runtime(unpack_returned_tuples=True)
            lua.execute(BENCHMARK)
            system = make_system(lua, source, None if variant == "before" else False)
            def measure(lua=lua, system=system, case=case):
                if case == "line_callbacks":
                    return lua.globals()["measure_readmarks"](system, loops, 128, False)
                return lua.globals()["measure_calls"](system, loops)
            # Each variant owns an isolated Lua state, warmed without reloading
            # hundreds of unrelated module closures into its JIT trace cache.
            measure();measure()
            fixtures[(variant, case)] = (lua, measure)
    for repeat in range(repeats):
        # Alternate order to reduce systematic warm-up/system-load bias.
        order = ("before", "after") if repeat % 2 == 0 else ("after", "before")
        for variant in order:
            for case in timings:
                lua, measure = fixtures[(variant, case)]
                lua.eval("collectgarbage")("collect")
                began = time.perf_counter()
                value = measure()
                if case == "syscall_counters":
                    syscall_results[variant] = value
                timings[case][variant].append((time.perf_counter() - began) * 1000)
    lua = runtime(unpack_returned_tuples=True)
    lua.execute(BENCHMARK)
    effects = {}
    profiles = {}
    for variant, source in (("before", before), ("after", after)):
        system = make_system(lua, source, None if variant == "before" else False)
        marked, profile = lua.globals()["measure_readmarks"](system, 10000, 128, True)
        profiles[variant] = {key: value for key, value in profile["lines"].items()}
        effects[variant] = {"dirty_callback_count": marked, "unique_persisted_readmarks": len(profiles[variant])}
    assert profiles["before"] == profiles["after"], "A/B readmarks differ"
    assert syscall_results["before"] == syscall_results["after"], "A/B syscall results differ"
    return {"iterations_per_sample": loops, "samples_per_case": repeats,
            "timings": {case: {"before_ms": statistics.median(values["before"]),
                               "after_ms": statistics.median(values["after"]),
                               "speedup": statistics.median(values["before"]) / statistics.median(values["after"]),
                               "samples_ms": values} for case, values in timings.items()},
            "readmark_profile_equivalent": True, "syscall_result_and_state_equivalent": True,
            "syscall_checksum_and_seed": syscall_results["after"],
            "repeated_line_dirty_requests": effects}


def run(baseline=None):
    from lupa.lua51 import LuaRuntime
    from lupa.luajit21 import LuaRuntime as LuaJITRuntime

    source_path = ROOT / "player/runtime/majiro_syscalls.lua"
    source = source_path.read_text(encoding="utf8")
    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "scope": "desktop production Lua callbacks and full PLAYER_TICK boot wiring; synthetic workload, not Android FPS",
              "runtimes": {}, "source_sha256": {str(path.relative_to(ROOT)): sha256(path) for path in (
                  source_path, ROOT / "player/runtime/player_boot.lua")}}
    for name, runtime in (("lua51", LuaRuntime), ("luajit21", LuaJITRuntime)):
        lua = runtime(unpack_returned_tuples=True)
        lua.globals()["SYSTEM"] = make_system(lua, source)
        lua.globals()["CODEC"] = lua.execute((ROOT / "player/runtime/majiro_codec.lua").read_text(encoding="utf8"))
        checks = lua.execute(READMARK_CHECKS)
        restored = make_system(lua, source)
        restored["state"]["progress"] = lua.globals()["RESTORED_PROGRESS"]
        lua.globals()["RESTORED_SYSTEM"] = restored
        lua.execute("""RESTORED_SYSTEM.line_changed({thread_id=1,frames={{}}},
          {script={name='hashless.mjo',line_count=3},line=0})
          assert(RESTORED_SYSTEM.state.current_line_read==true)""")
        system = make_system(lua, source)
        lua.globals()["SYSTEM"] = system
        lua.execute("SYSTEM.invoke({fail=function(self,why)error(why)end},0xf6416e87,{},true);assert(next(SYSTEM.state.calls)~=nil)")
        system = make_system(lua, source, False)
        lua.globals()["SYSTEM"] = system
        lua.execute("SYSTEM.invoke({fail=function(self,why)error(why)end},0xf6416e87,{},true);assert(next(SYSTEM.state.calls)==nil)")
        dispatch_checks = lua.execute(DISPATCH_CHECKS)
        dynamic_checks = lua.execute(DISPATCH_DYNAMIC_CHECKS)
        row = {"readmark_and_counter_checks": checks + 3, "dispatch_contract_checks": dispatch_checks,
               "dispatch_provider_liveness_checks": dynamic_checks,
               "boot_deadline_cases": boot_checks(runtime)}
        if baseline:
            row["benchmark"] = benchmark(runtime, Path(baseline).read_text(encoding="utf8"), source)
        report["runtimes"][name] = row
    if baseline:
        report["baseline"] = str(Path(baseline).resolve())
        report["baseline_sha256"] = sha256(Path(baseline))
    folder = archive_dir("p0_lua_performance")
    report["evidence"] = str(folder.relative_to(ROOT))
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/p0_lua_performance.json", report)
    print(json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, help="exact archived pre-change majiro_syscalls.lua for A/B timings")
    args = parser.parse_args()
    run(args.baseline)
