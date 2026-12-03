"""Compare exact archived and production syscall dispatch with opt-in counters disabled."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import statistics
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from test_p0_lua_performance import make_system, DISPATCH_CHECKS


WORKLOAD = r'''
function measure(system,count,kind)
  local vm={fail=function(self,why)error(why,0)end}
  local args,empty={1000},{}
  local random_hash
  for hash,name in pairs(system.state.names)do
    if name=='$rand'then random_hash=hash;break end
  end
  assert(random_hash,'random syscall hash missing')
  local checksum=0
  for i=1,count do
    if kind=='known'or(kind=='mixed'and i%2==0)then
      checksum=checksum+system.invoke(vm,random_hash,args,true)
    else
      system.state.current_line_read=i%2==0
      checksum=checksum+system.invoke(vm,0xf6416e87,empty,true)
    end
  end
  return checksum,system.state.random_seed
end
'''


def run(baseline, iterations=1000000, repeats=7):
    from lupa.lua51 import LuaRuntime
    from lupa.luajit21 import LuaRuntime as LuaJITRuntime

    baseline = Path(baseline).resolve()
    current = ROOT / "player/runtime/majiro_syscalls.lua"
    sources = {"before": baseline.read_text(encoding="utf8"),
               "after": current.read_text(encoding="utf8")}
    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "scope": "desktop production syscall dispatch; synthetic known, unnamed native and mixed calls; both variants use stats_enabled=false",
              "iterations_per_sample": iterations, "samples_per_case": repeats,
              "baseline": str(baseline), "baseline_sha256": sha256(baseline),
              "current": str(current), "current_sha256": sha256(current), "runtimes": {}}
    for engine, runtime in (("lua51", LuaRuntime), ("luajit21", LuaJITRuntime)):
        cases = {}
        for case in ("known", "unnamed", "mixed"):
            fixtures, values = {}, {}
            samples = {variant: [] for variant in sources}
            for variant, source in sources.items():
                lua = runtime(unpack_returned_tuples=True)
                lua.execute(WORKLOAD)
                system = make_system(lua, source, False)
                lua.globals()["SYSTEM"] = system
                assert lua.execute(DISPATCH_CHECKS) == 5
                # Contract probes use a separate state from measured RNG/input.
                system = make_system(lua, source, False)
                measure = lua.globals()["measure"]
                measure(system, iterations // 10, case)
                measure(system, iterations // 10, case)
                fixtures[variant] = (lua, system, measure)
            for repeat in range(repeats):
                for variant in (("before", "after") if repeat % 2 == 0 else ("after", "before")):
                    lua, system, measure = fixtures[variant]
                    lua.eval("collectgarbage")("collect")
                    began = time.perf_counter()
                    values[variant] = measure(system, iterations, case)
                    samples[variant].append((time.perf_counter() - began) * 1000)
            assert values["before"] == values["after"], (engine, case, values)
            before, after = (statistics.median(samples[variant]) for variant in ("before", "after"))
            cases[case] = {"before_ms": before, "after_ms": after, "speedup": before / after,
                           "change_percent": 100 * (after / before - 1), "samples_ms": samples,
                           "checksum_and_rng_seed": values["after"], "output_and_state_equivalent": True}
        report["runtimes"][engine] = cases
    folder = archive_dir("lua_dispatch_benchmark")
    report["evidence"] = str(folder.relative_to(ROOT))
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/lua_dispatch_benchmark.json", report)
    print(json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--iterations", type=int, default=1000000)
    parser.add_argument("--repeats", type=int, default=7)
    arguments = parser.parse_args()
    if arguments.iterations < 10 or arguments.repeats < 1:
        parser.error("--iterations must be >=10 and --repeats must be >=1")
    run(arguments.baseline, arguments.iterations, arguments.repeats)
