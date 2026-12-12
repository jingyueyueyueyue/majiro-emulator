"""Compare production tick transaction gating and VM deadlines without file hashes."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import time

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("convert", "build")]
from port_common import ROOT, timestamp, write_json

BASE = ROOT / "archive/2026-12/20261203_render_followup"


def available_variants(baseline, current):
    return ([("before", baseline)] if baseline.is_file() else []) + [("after", current)]


def production_tick(source):
    # Supply a deterministic clock, but take the deadlines, phase helpers
    # and flush interval from the same version as the tick under test.
    start = source.index("\n", source.index("local budget_clock=")) + 1
    timing = source[start:source.index("local last_font_quality", start)]
    return timing + source[source.index("function PLAYER_TICK("):source.index("\nfunction PLAYER_SHUTDOWN")]


def gate(runtime, source):
    tick = production_tick(source)
    helpers = source[source.index("local tick_serial=0"):source.index("options.native_present=function()")]
    lua = runtime(unpack_returned_tuples=True)
    lua.execute(r'''
      STATE={frontbuffer=1,invalidate=true,invalidate_depth=0,dirty=true,settings={},
        present_requested=0,present_completed=0}
      METRICS={submitted=0,suspended=0,sprites=0}
      HOST={graphics=function(request)
        METRICS.submitted=METRICS.submitted+1
        if STATE.invalidate==false then METRICS.suspended=METRICS.suspended+1 end
        return 'OK'
      end}
    ''')
    prefix = r'''
      local clock,last_font_quality,last_present_reply=0,nil,nil
      local configuration={environment={}}
      local budget_clock=function()return 0 end
      local submitted_frames=0
      local save_maintenance={step=function()end}
      local update_online,update_instruction_hook,complete_presents,record_present=
        function()end,function()end,function()end,function()end
      local vm={status='waiting',steps=0,section_script_count=0,run=function()end,frame=function()end}
      local system={state=STATE,poll=function()end,dialogs={active=function()return false end},
        saves={flush=function()end,maintenance_step=function()end},
        sprites={update=function()METRICS.sprites=METRICS.sprites+1 end,present_rows=function()return ''end},
        screen={present=function()return 'presentview 1 0 0 0 screen\n'end},presented=function()end}
    '''
    lua.execute(prefix + helpers + tick)
    elapsed = []
    for repeat in range(7):
        began = time.perf_counter()
        result = lua.execute(r'''
          STATE.invalidate=true;STATE.invalidate_depth=0;STATE.dirty=true;STATE.ui_waiting=false
          METRICS.submitted=0;METRICS.suspended=0;METRICS.sprites=0
          PLAYER_TICK(0,{})
          local started=os.clock()
          for i=1,500 do
            STATE.invalidate=false;STATE.invalidate_depth=1;STATE.dirty=true
            PLAYER_TICK(i*48,{})
            STATE.dirty=true;PLAYER_TICK(i*48+16,{})
            STATE.invalidate=true;STATE.invalidate_depth=0;STATE.dirty=true
            PLAYER_TICK(i*48+32,{})
          end
          return METRICS.submitted,METRICS.suspended,(os.clock()-started)*1000
        ''')
        elapsed.append((time.perf_counter() - began) * 1000)
    # First input-ready scene is still allowed on a fresh suspended host.
    fresh = runtime(unpack_returned_tuples=True)
    fresh.execute("STATE={frontbuffer=1,invalidate=false,invalidate_depth=1,ui_waiting=true,settings={}};METRICS={sprites=0};HOST={graphics=function()return 'OK'end}")
    fresh.execute(prefix + helpers + tick)
    fresh.execute("PLAYER_TICK(0,{});assert(STATE.invalidate==false and STATE.invalidate_depth==1)")
    return {"cycles": 500, "ticks_per_cycle": 3, "present_submissions": result[0],
            "submissions_inside_suspended_transaction": result[1],
            "tick_loop_median_ms": statistics.median(elapsed), "samples_ms": elapsed,
            "bootstrap_preserves_nested_counter": True}


def draw_wait_checks(runtime):
    from test_p0_lua_performance import make_system, boot_checks
    lua = runtime(unpack_returned_tuples=True)
    source = (ROOT / "player/runtime/majiro_syscalls.lua").read_text(encoding="utf8")
    lua.globals()["SYSTEM"] = make_system(lua, source)
    checks = lua.execute(r'''
      local p=SYSTEM.providers;local vm={}
      p['$invalidate_disable'](vm,{});p['$invalidate_disable'](vm,{})
      p['$draw_wait'](vm,{})
      assert(SYSTEM.state.invalidate_depth==2 and vm.waiting==nil and SYSTEM.state.present_requested==0)
      p['$invalidate_enable'](vm,{})
      assert(SYSTEM.state.invalidate==false)
      p['$invalidate_enable'](vm,{})
      assert(SYSTEM.state.invalidate==true and SYSTEM.state.dirty)
      p['$draw_wait'](vm,{})
      assert(vm.waiting.kind=='time')
      return 5
    ''')
    return {"nested_invalidation_and_draw_wait_checks": checks, "host_monotonic_boot": boot_checks(runtime)}


def native_present_checks(runtime):
    """Exercise the exact save-rebuild callback and real receipt bookkeeping."""
    source = (ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8")
    receipts = source[source.index("local submitted_frames=0"):source.index("local last_present_reply")]
    helpers = source[source.index("local tick_serial=0"):source.index("vm:begin('start.mjo')")]
    lua = runtime(unpack_returned_tuples=True)
    fixture = r'''
      local clock=0
      local configuration={environment={}}
      local options={}
      local vm={host_budget_exhausted=false}
      local ack_sequence,draws,updates=0,0,0
      HOST={present_receipt=function()return ack_sequence end,
        graphics=function()draws=draws+1;return 'OK'end}
    ''' + receipts + r'''
      system={state={frontbuffer=1,invalidate=false,invalidate_depth=1,ui_waiting=true,
        present_requested=5,present_completed=4},
        sprites={update=function()updates=updates+1 end,present_rows=function()return ''end},
        screen={present=function()return 'presentview 1 0 0 0 screen\n'end}}
      system.presented=function(generation)system.state.present_completed=math.max(system.state.present_completed,generation)end
    ''' + helpers + r'''
      options.native_present()
      assert(draws==0 and submitted_frames==0 and #pending_presents==0 and updates==0)
      assert(system.state.dirty and system.state.present_completed==4)
      -- A native reconstruction caller cannot claim the bootstrap exception.
      publish_present(1,true)
      assert(draws==1 and submitted_frames==1 and #pending_presents==1)
      publish_present(1,true);options.native_present()
      assert(draws==1 and submitted_frames==1 and #pending_presents==1)
      assert(system.state.invalidate_depth==1 and system.state.present_completed==4)
      ack_sequence=1;complete_presents()
      assert(system.state.present_completed==5 and #pending_presents==0)
      system.state.present_requested=6;system.state.invalidate=true;system.state.invalidate_depth=0
      options.native_present()
      assert(draws==2 and submitted_frames==2 and #pending_presents==1 and system.state.present_completed==5)
      ack_sequence=2;complete_presents()
      assert(system.state.present_completed==6 and #pending_presents==0)
      vm.host_budget_exhausted=true
      options.native_present()
      assert(draws==2 and #pending_presents==0 and system.state.dirty)
      system.state.present_requested=7
      options.native_present()
      assert(draws==3 and #pending_presents==1 and system.state.present_completed==6)
      ack_sequence=3;complete_presents()
      assert(system.state.present_completed==7)
      return 12
    '''
    return {"checks": lua.execute(fixture), "suspended_native_save_submissions": 0,
            "bootstrap_submissions": 1, "blocked_submission_created_receipt": False,
            "prior_completed_frame_receipt_preserved": True, "enabled_native_rebuild_submissions": 1}


def source_boundary_checks(runtime):
    lua = runtime(unpack_returned_tuples=True)
    lua.globals()["VM"] = lua.execute((ROOT / "player/runtime/majiro_vm.lua").read_text(encoding="utf8"))
    lua.globals()["OPS"] = lua.execute((ROOT / "player/tables/opcodes.lua").read_text(encoding="utf8"))
    return lua.execute(r'''
      local function make(kind)
        local code=kind and {{0,0x835,1,0},{8,0x82c,0}}or{{0,0x82c,0}}
        local v=VM.new{opcodes=OPS,loader=function(name)return {name=name,main=0,functions={},code=code}end,
          stats_enabled=false,trace_limit=0,
          syscall=function(owner)owner.waiting={kind=kind,until_ms=100};return 0 end}
        v:begin('boundary.mjo');return v
      end
      local v=make();v:run(30000)
      assert(v.steps==30000 and v.host_budget_exhausted)
      v=make();v:run(30000,0.010,function()return 0.012 end,0.032)
      assert(v.steps==32 and v.host_budget_exhausted)
      for _,kind in ipairs{'yield','time','present'}do
        v=make(kind);v:run(1)
        if kind=='yield'then
          assert(v.steps==1 and not v.waiting and v.host_budget_exhausted,
            'an immediate source yield was published as a completed display boundary')
        else
          assert(v.steps==1 and v.waiting.kind==kind and not v.host_budget_exhausted,
            'a timed/present wait was treated as a host instruction slice')
        end
      end
      for _,kind in ipairs{'yield','time','present'}do
        v=make(kind)
        v:run(30000,0.010,function()return 0.012 end,0.032)
        if kind=='yield'then
          assert(not v.waiting and v.host_budget_exhausted,
            'wall deadline must preserve dirty across a source-only quantum yield')
        else
          assert(v.waiting.kind==kind and not v.host_budget_exhausted,
            'wall deadline hid a completed source wait boundary')
        end
      end
      v=make('time')
      v.threads[2]={id=2,frames={{}},stack={},stack_types={},globals={},finished=false}
      v.thread_positions={[1]=1,[2]=2}
      v.active_thread_ids=function()return {1,2}end
      v:run(30000,0.010,function()return 0.012 end,0.032)
      assert(v.waiting.kind=='time' and v.host_budget_exhausted,
        'the main source wait hid another runnable thread')
      return 9
    ''')


EXTRA_NATIVE = r'''
local transaction_metrics={}
for _,native in ipairs{false,true}do
  local open=true
  local code=string.rep(ins(0x191),160)..ins(0x835,dword(1)..word(0))..ins(0x82b)
  local script=PUSH_SCRIPT(mjo(code))
  local v=VM.new{opcodes=OPS,loader=function()return script end,
    native_run=native and NATIVE_RUN or nil,stats_enabled=false,trace_limit=0,
    transaction_active=function()return open end,
    syscall=function(owner)open=false;owner.waiting={kind='yield'};return 0 end}
  v:begin(script.name)
  v:run(30000,0.010,function()return v.steps*0.0001 end,0.032)
  local first_steps=v.steps
  local remained_open=open
  -- Closing the source transaction ends the soft-budget grace. The first
  -- source yield is runnable, but its continuation must wait for host time.
  if EXPECT_GRACE then assert(not open and v.steps==161 and v.host_transaction_grace and v.host_budget_exhausted)
  else assert(open and v.steps==128)end
  local never=make(bytes,native)
  never.transaction_active=function()return true end
  never:run(30000,0.010,function()return never.steps*0.0001 end,0.032)
  if EXPECT_GRACE then assert(never.steps==320 and never.host_budget_exhausted)
  else assert(never.steps==128)end
  local steps=make(bytes,native);steps.transaction_active=function()return true end
  steps:run(30000,0.010,function()return 0.012 end,0.032)
  if EXPECT_GRACE then assert(steps.steps==30000)else assert(steps.steps==32)end
  local yield_script=PUSH_SCRIPT(mjo(ins(0x835,dword(1)..word(0))..integer(0)..ins(0x82b)))
  local yielded=VM.new{opcodes=OPS,loader=function()return yield_script end,
    native_run=native and NATIVE_RUN or nil,stats_enabled=false,trace_limit=0,
    transaction_active=function()return true end,
    syscall=function(owner)owner.waiting={kind='yield'};return 0 end}
  yielded:begin(yield_script.name)
  yielded:run(30000,0.010,function()return 0.012 end,0.032)
  if EXPECT_GRACE then assert(yielded.steps==3 and yielded.status=='finished','source-only yield failed to continue to return')
  else assert(yielded.steps==1,'baseline source yield changed')end
  print(string.format('{"native":%s,"transaction_steps_first_tick":%d,"transaction_remained_open":%s,"simulated_first_tick_ms":%.2f,"unclosed_transaction_steps":%d,"simulated_hard_limit_ms":%.2f,"instruction_limit_steps":%d,"yield_steps":%d}',
    tostring(native),first_steps,tostring(remained_open),first_steps*0.1,never.steps,never.steps*0.1,steps.steps,yielded.steps))
end
'''


def native_checks(folder):
    from build_player_core import msvc_environment
    from majiro_mjo import opcode_table
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    definitions = opcode_table()
    (folder / "majiro_opcodes.hpp").write_text(
        '#pragma once\n#include <array>\n#include <cstdint>\nnamespace majiro{\n'
        'struct Opcode{uint16_t code;const char* encoding;};\n'
        f'inline constexpr std::array<Opcode,{len(definitions)}> kOpcodes={{{{\n' +
        ',\n'.join(f'{{{code},"{encoding}"}}' for code, (_, encoding) in sorted(definitions.items())) +
        '\n}};}\n', encoding="ascii")

    def command(label, args, cwd=folder, timeout=180):
        result = subprocess.run(list(map(str, args)), cwd=cwd, env=env, capture_output=True, timeout=timeout)
        (folder / (label + ".log")).write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(label + " failed: " + str(folder / (label + ".log")))
        return result.stdout.decode("utf8")

    output = {}
    try:
        for kind in ("lua51", "luajit21"):
            work = folder / kind
            work.mkdir(exist_ok=True)
            if kind == "lua51":
                include = ROOT / "references/player/lua/src"
                sources = sorted(path for path in include.glob("*.c") if path.name not in {"lua.c", "luac.c", "print.c"})
                command(kind + "_compile", [compiler, "/nologo", "/O2", "/MT", "/c", "/D_CRT_SECURE_NO_WARNINGS",
                    "/Fo" + str(work) + os.sep, *sources], work)
                objects = list(work.glob("*.obj"))
            else:
                source = ROOT / "references/player/LuaJIT"
                shutil.copytree(source, work / "source", ignore=shutil.ignore_patterns(".git", "*.o", "*.obj", "*.a", "*.lib", "*.exe", "*.dll"))
                include = work / "source/src"
                command(kind + "_compile", ["cmd.exe", "/d", "/c", "msvcbuild.bat", "static"], include)
                objects = [include / "lua51.lib"]
            executable = work / "native_vm_probe.exe"
            command(kind + "_probe", [compiler, "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/fp:strict", "/utf-8",
                "/I" + str(folder), "/I" + str(ROOT / "player/core"), "/I" + str(include),
                "/Fo" + str(work) + os.sep, "/Fe" + str(executable), ROOT / "scripts/tests/native_vm_probe.cpp",
                ROOT / "player/core/lua_script.cpp", ROOT / "player/core/majiro_core.cpp", *objects], work)
            output[kind] = {}
            for variant, vm in available_variants(BASE / "before/player/runtime/majiro_vm.lua", ROOT / "player/runtime/majiro_vm.lua"):
                checks = (ROOT / "scripts/tests/native_vm_checks.lua").read_text(encoding="utf8")
                checks = checks.replace("PROJECT_ROOT..'/player/runtime/majiro_vm.lua'", json.dumps(vm.as_posix()))
                checks = "local EXPECT_GRACE=" + str(variant == "after").lower() + "\n" + checks + EXTRA_NATIVE
                check_path = folder / (kind + "_" + variant + "_checks.lua")
                check_path.write_text(checks, encoding="utf8")
                rows = command(kind + "_" + variant + "_run", [executable, ROOT, check_path])
                output[kind][variant] = [json.loads(line) for line in rows.splitlines() if line.startswith("{")]
    finally:
        for kind in ("lua51", "luajit21"):
            work = folder / kind
            if work.exists():
                assert work.resolve().is_relative_to(folder.resolve())
                shutil.rmtree(work)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", action="store_true", help="compile and run real C++ native VM on both Lua runtimes")
    args = parser.parse_args()
    from lupa.lua51 import LuaRuntime
    from lupa.luajit21 import LuaRuntime as LuaJITRuntime
    folder = BASE / "transaction_publication"
    folder.mkdir(parents=True, exist_ok=True)
    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "baseline_available": (BASE / "before/player/runtime/player_boot.lua").is_file(),
              "scope": "production PLAYER_TICK, deterministic transaction workload and real VM; desktop timings are not Android FPS",
              "evidence": str(folder.relative_to(ROOT)), "gate": {}}
    report["semantics"] = {}
    for name, runtime in (("lua51", LuaRuntime), ("luajit21", LuaJITRuntime)):
        report["semantics"][name] = draw_wait_checks(runtime)
        report["semantics"][name]["native_present_gate"] = native_present_checks(runtime)
        report["semantics"][name]["source_boundary_checks"] = source_boundary_checks(runtime)
        row = {}
        for variant, path in available_variants(BASE / "before/player/runtime/player_boot.lua", ROOT / "player/runtime/player_boot.lua"):
            row[variant] = gate(runtime, path.read_text(encoding="utf8"))
        if "before" in row:
            assert row["before"]["submissions_inside_suspended_transaction"] == 1000
        assert row["after"]["submissions_inside_suspended_transaction"] == 0
        assert row["after"]["present_submissions"] == 501
        report["gate"][name] = row
    if args.native:
        report["native_baseline_available"] = (BASE / "before/player/runtime/majiro_vm.lua").is_file()
        report["native_vm"] = native_checks(folder)
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/transaction_publication.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
