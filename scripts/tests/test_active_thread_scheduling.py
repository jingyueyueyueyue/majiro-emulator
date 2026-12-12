"""Verify live-context traversal against legacy scheduling; optional source A/B."""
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


HARNESS = r'''
function make_fixture()
  local script={name='live-contexts.mjo',source_sha256='fixture',main=0,
    functions={{7,100},{8,200},{9,300},{10,400}},code={
    {0,0x835,1,0},{8,0x82c,0},
    {100,0x800,7},{106,0x82b},
    {200,0x847,220},{206,0x835,1,0},{214,0x82c,206},
    {220,0x844},{222,0x800,11},{228,0x210,32,99,-1},{238,0x800,0},{244,0x82b},
    {300,0x800,33},{306,0x210,32,100,-1},{316,0x800,0},{322,0x82b},
    {400,0x835,1,0},{408,0x82c,400}}}
  local log={}
  local vm=VM.new{opcodes=OPS,loader=function()return script end,
    syscall=function(v)log[#log+1]=v.thread_id;v.waiting={kind='yield'};return 0 end,
    stats_enabled=false,trace_limit=0}
  vm:begin(script.name);vm.waiting={kind='input'};vm:save_thread()
  return vm,log
end
function capture(v)
  local exported=v:export_state()
  local position=0
  local ids={}
  for i,id in ipairs(v.thread_order)do
    local present=not v.threads[id].finished or id==1 or id==v.thread_id
    assert(present==(exported.threads[id]~=nil),'serialized thread membership changed')
    if present then
      ids[#ids+1]=id
      if i<=v.schedule_cursor then position=#ids end
    end
  end
  assert(table.concat(ids,',')==table.concat(exported.thread_order,','))
  assert(exported.schedule_cursor==position,'checkpoint lost the round-robin cursor')
  return CODEC.encode(exported)
end
function check_scenarios()
  local snapshots={}
  local v,log=make_fixture()
  local records={}
  for i=1,256 do
    local id=v:spawn(7,{},false);records[id]=v.threads[id]
    assert(v:run(50)=='waiting' and v.threads[id].finished)
  end
  if v.active_thread_ids then assert(#v:active_thread_ids()==1)end
  for id,record in pairs(records)do assert(v.threads[id]==record and record.finished)end
  assert(#v.thread_order==257 and v.next_thread==258)
  snapshots[#snapshots+1]=capture(v)
  v:select_thread(40);capture(v);v:select_thread(1)
  local first=v:spawn(10,{},false)
  local cleanup=v:spawn(8,{},false)
  local child=v:spawn(10,{},true)
  for i=1,4 do v:run(13);snapshots[#snapshots+1]=capture(v)end
  v:terminate(cleanup)
  for i=1,4 do v:run(30);snapshots[#snapshots+1]=capture(v)end
  local ending=v:spawn(7,{},false)
  v.threads[ending].at_end={script='live-contexts.mjo',offset=300}
  v:run(40);snapshots[#snapshots+1]=capture(v)
  assert(v.threads[cleanup].finished and v.globals[1][99]==11 and v.globals[1][100]==33)
  v:select_thread(2);v:exec_at(v:load('live-contexts.mjo'),400,{},true);v:select_thread(1)
  for i=1,4 do v:run(11);snapshots[#snapshots+1]=capture(v)end
  assert(not v.threads[2].finished and v.next_thread==262)
  assert(v.threads[first].id==first and v.threads[child].owner==1)
  local saved=CODEC.decode(capture(v));local restored=make_fixture()
  restored:import_state(saved)
  assert(capture(restored)==capture(v),'checkpoint changed scheduling state')
  for i=1,4 do restored:run(17);snapshots[#snapshots+1]=capture(restored)end
  restored:exit_context(5);restored:run(100)
  assert(restored.next_thread==2 and #restored.thread_order==1 and restored.thread_id==1)
  snapshots[#snapshots+1]=capture(restored)
  -- Mutation during poll traversal must keep the original historical order.
  local m=make_fixture();local old=m:spawn(7,{},false);m:run(50)
  local a=m:spawn(10,{},false);local b=m:spawn(10,{},false);local visited={}
  m:each_thread(function()
    local id=m.thread_id;visited[#visited+1]=id
    if id==1 then
      m:select_thread(old);m:exec_at(m:load('live-contexts.mjo'),400,{},true);m:select_thread(1)
      m:spawn(10,{},false)
    elseif id==a then m:push(0);m:finish()
    elseif id==b then
      m:select_thread(old);m:exec_at(m:load('live-contexts.mjo'),400,{},true);m:select_thread(b)
    end
  end)
  assert(table.concat(visited,',')=='1,2,3,4,5','poll traversal skipped or repeated a context')
  snapshots[#snapshots+1]=capture(m)
  -- A finished main record remains selectable and can be reactivated.
  local main=make_fixture();main.waiting=nil;main:exec_at(main:load('live-contexts.mjo'),100,{},true)
  main:run(20);assert(main.threads[1].finished)
  if main.active_thread_ids then assert(#main:active_thread_ids()==0)end
  capture(main)
  main:exec_at(main:load('live-contexts.mjo'),400,{},true);main.status='running';main:run(20)
  assert(not main.threads[1].finished and main.waiting.kind=='yield')
  snapshots[#snapshots+1]=capture(main)
  return snapshots,table.concat(log,',')
end
function prepare_benchmark(history)
  local v=make_fixture()
  for i=1,history do v:spawn(7,{},false);v:run(20)end
  assert(v.next_thread==history+2 and #v.thread_order==history+1)
  if v.active_thread_ids then assert(#v:active_thread_ids()==1)end
  return v
end
function combined_cleanup()
  local v=make_fixture()
  local id=v:spawn(8,{},false)
  v.threads[id].at_end={script='live-contexts.mjo',offset=300}
  v:run(30);v:terminate(id);v:run(100)
  assert(v.threads[id].finished and v.globals[1][99]==11 and v.globals[1][100]==33)
end
function scan_ticks(v,count)
  local event={buttons=0,held_buttons=0}
  for i=1,count do SYSTEM.poll(v,event);v:run(30000);SYSTEM.next_wake(v)end
  return v.steps,v.next_thread,v.thread_id,v.schedule_cursor
end
'''


def make_runtime(kind, vm_source, syscall_source):
    from importlib import import_module
    lua = import_module("lupa." + kind).LuaRuntime(unpack_returned_tuples=True)
    lua.globals().VM = lua.execute(vm_source)
    lua.globals().OPS = lua.execute((ROOT / "player/tables/opcodes.lua").read_text(encoding="utf8"))
    lua.globals().CODEC = lua.execute((ROOT / "player/runtime/majiro_codec.lua").read_text(encoding="utf8"))

    def module(name):
        return lua.execute(player_path(name).read_text(encoding="utf8"))

    options = lua.table_from({"names": module("resources/scripts/syscall_names.lua"),
                             "width": 1280, "height": 720, "modules": module,
                             "source_identity": "live-context-fixture",
                             "now": lua.eval("function()return 0 end"), "stats_enabled": False})
    for key in ("config_files", "config_lines", "environment", "resource_names", "image_metadata", "movies"):
        options[key] = lua.table()
    lua.globals().SYSTEM = lua.execute(syscall_source)["new"](options)
    lua.execute(HARNESS)
    return lua


def run(baseline=None, history=6000, iterations=1000, samples=5):
    folder = archive_dir("active_thread_scheduling")
    vm_path = ROOT / "player/runtime/majiro_vm.lua"
    sys_path = ROOT / "player/runtime/majiro_syscalls.lua"
    current = (vm_path.read_text(encoding="utf8"), sys_path.read_text(encoding="utf8"))
    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "scope": "desktop production VM scheduling and synthetic historical-context traversal",
              "source_sha256": {str(path.relative_to(ROOT)): sha256(path) for path in (vm_path, sys_path)},
              "runtimes": {}}
    for kind in ("lua51", "luajit21"):
        after = make_runtime(kind, *current)
        snapshots, trace = after.globals().check_scenarios()
        after.globals().combined_cleanup()
        record = {"state_snapshots": len(snapshots), "checks": ["long_spawn_finish_retains_objects",
            "round_robin_and_budget", "at_end_and_destructor", "child_termination", "exec_at_reactivation",
            "checkpoint_roundtrip", "context_reset", "poll_callback_mutations", "main_reactivation"]}
        record["combined_at_end_destructor_regression"] = "passed"
        if baseline:
            paths = [baseline / "player/runtime/majiro_vm.lua", baseline / "player/runtime/majiro_syscalls.lua"]
            before = make_runtime(kind, *(path.read_text(encoding="utf8") for path in paths))
            old_snapshots, old_trace = before.globals().check_scenarios()
            assert list(snapshots.values()) == list(old_snapshots.values()), kind + " serialized scheduling states changed"
            assert trace == old_trace, kind + " execution order changed"
            record["legacy_state_and_execution_trace_equal"] = True
            try:
                before.globals().combined_cleanup()
            except Exception as error:
                assert "attempt to compare number with nil" in str(error)
                record["legacy_combined_cleanup_failure"] = str(error)
            else:
                raise AssertionError("legacy at_end/destructor crash no longer reproduced")
            prepared = {"before": before.globals().prepare_benchmark(history),
                        "after": after.globals().prepare_benchmark(history)}
            timings = {"before": [], "after": []}
            outputs = {}
            before.globals().scan_ticks(prepared["before"], 100)
            after.globals().scan_ticks(prepared["after"], 100)
            for sample in range(samples):
                for label in (("before", "after") if sample % 2 == 0 else ("after", "before")):
                    state = before if label == "before" else after
                    begin = time.perf_counter()
                    outputs[label] = state.globals().scan_ticks(prepared[label], iterations)
                    timings[label].append((time.perf_counter() - begin) * 1000)
            assert outputs["before"] == outputs["after"], kind + " benchmark state differs"
            first, last = (statistics.median(timings[label]) for label in ("before", "after"))
            record["benchmark"] = {"historical_finished": history, "active": 1,
                "ticks_per_sample": iterations, "samples": samples, "before_ms": first, "after_ms": last,
                "change_percent": (last / first - 1) * 100, "samples_ms": timings,
                "final_state_equal": True}
            report["baseline_sha256"] = {str(path.relative_to(baseline)): sha256(path) for path in paths}
        report["runtimes"][kind] = record
    report["evidence"] = str(folder.relative_to(ROOT))
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/active_thread_scheduling.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--history", type=int, default=6000)
    parser.add_argument("--iterations", type=int, default=1000)
    parser.add_argument("--samples", type=int, default=5)
    args = parser.parse_args()
    run(args.baseline, args.history, args.iterations, args.samples)
