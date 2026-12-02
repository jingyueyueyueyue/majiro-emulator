"""Verify resettable 64-bit target VTimer arithmetic and the production Lua ABI."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import subprocess
import sys
from lupa.lua51 import LuaRuntime

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/build"))
sys.path.insert(0, str(ROOT / "scripts/convert"))
from build_player_core import msvc_environment
from port_common import archive_dir, sha256

CPP = r'''
#include "psp_vtimer.hpp"
#include <chrono>
#include <iostream>
#include <thread>
using majiro::psp_host::VirtualTimer;
int checks=0;
void check(bool b){++checks;if(!b)throw std::runtime_error("check "+std::to_string(checks));}
template<class F>void reject(F action){bool rejected=false;try{action();}catch(const std::runtime_error&){rejected=true;}check(rejected);}
int main(){
 VirtualTimer t;
 reject([&]{t.read(1,0);});
 auto g=t.create(100);check(g==1&&!t.running(g)&&t.read(g,999)==0);
 reject([&]{t.create(100);});reject([&]{t.read(g+1,100);});reject([&]{t.stop(g,100);});
 check(t.set(g,1000,57)==0&&t.read(g,1234)==57);
 t.start(g,2000);check(t.running(g)&&t.read(g,2001)==58);
 reject([&]{t.start(g,2001);});reject([&]{t.read(g,1999);});
 check(t.set(g,2100,UINT64_MAX-2)==157);
 check(t.read(g,2101)==UINT64_MAX-1&&t.read(g,2103)==0);
 check(t.set(g,2200,UINT64_C(0xffffffff80000000))==97);
 check(t.read(g,2201)==UINT64_C(0xffffffff80000001));
 t.stop(g,2300);check(!t.running(g)&&t.read(g,9999)==UINT64_C(0xffffffff80000064));
 t.start(g,10000);check(t.read(g,10001)==UINT64_C(0xffffffff80000065));
 t.erase(g);reject([&]{t.read(g,10002);});
 auto newer=t.create(20000);check(newer==g+1&&t.read(newer,30000)==0);
 reject([&]{t.set(g,20000,0);});t.clear();reject([&]{t.start(newer,0);});
 auto third=t.create(0);check(third==newer+1);
 auto real=[](){return std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());};
 t.start(third,real());const auto before=t.read(third,real());
 std::this_thread::sleep_for(std::chrono::milliseconds(5));
 const auto after=t.read(third,real());check(after>before);
 const auto reset_at=real();t.set(third,reset_at,58);check(t.read(third,real())>=58);
 std::cout<<"{\"checks\":"<<checks<<",\"actual_monotonic_elapsed_microseconds\":"<<after-before<<"}";
}
'''


def verify():
    paths = [Path(__file__), ROOT / "player/core/psp_vtimer.hpp", ROOT / "player/android/psp_vtimer.hpp",
             ROOT / "player/runtime/majiro_psp_vtimer.lua"]
    before = {str(p): sha256(p) for p in paths}
    evidence = archive_dir("psp_vtimer")
    cpp, exe = evidence / "vtimer_checks.cpp", evidence / "vtimer_checks.exe"
    cpp.write_text(CPP, encoding="ascii")
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8",
               "/I" + str(ROOT / "player/core"), str(cpp), "/Fe" + str(exe), "/Fo" + str(evidence) + "/"]
    result = subprocess.run(command, cwd=evidence, env=env, capture_output=True)
    (evidence / "compile.txt").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError("VTimer native verification compilation failed: " + str(evidence))
    run = subprocess.run([str(exe)], cwd=evidence, check=True, capture_output=True, text=True)
    native = json.loads(run.stdout)
    exe.unlink()
    for path in evidence.glob("*.obj"): path.unlink()
    lua = LuaRuntime(unpack_returned_tuples=True)
    module = lua.execute((ROOT / "player/runtime/majiro_psp_vtimer.lua").read_text(encoding="utf-8"))
    providers, calls = {}, []
    snapshot = {"generation": 9, "low": -2147483648, "high": -1, "running": 1}
    def host(action, *args):
        calls.append((action, args))
        if action == "create": return 9
        if action == "capture": return lua.table_from(snapshot)
        if action == "rtc": return lua.table_from({"year": 2026, "month": 12, "day": 1,
            "hour": 23, "minute": 59, "second": 60, "microsecond": 999999})
        return 0
    options = lua.table_from({"psp_vtimer": host})
    module.install(lambda number, fn: providers.__setitem__(int(number), fn), lua.table(), options)
    checks = 0
    def check(value):
        nonlocal checks
        checks += 1
        if not value: raise AssertionError("VTimer Lua check " + str(checks))
    def call(name, *args): return providers[int(module.hashes[name])](lua.table(), lua.table_from(args))
    def reject(action):
        try: action()
        except Exception: check(True)
        else: raise AssertionError("Invalid VTimer call accepted")
    check(call("create") == 9)
    reject(lambda: call("field", 9, 1))
    check(call("start", 9) == 0 and calls[-1] == ("start", (9, None, None)))
    check(call("capture", 9) == 0)
    count = len(calls)
    check([call("field", 9, n) for n in range(4)] == [9, -2147483648, -1, 1] and len(calls) == count)
    reject(lambda: call("field", 8, 1)); reject(lambda: call("field", 9, 4))
    check(call("set", 9, -2147483648, -1) == 0 and calls[-1] == ("set", (9, -2147483648, -1)))
    reject(lambda: call("field", 9, 1))
    for invalid in (2147483648, -2147483649, 1.5): reject(lambda invalid=invalid: call("set", 9, invalid, 0))
    reject(lambda: call("capture", 8))
    snapshot["running"] = 2; reject(lambda: call("capture", 9)); snapshot["running"] = 0
    check(call("capture", 9) == 0 and call("field", 9, 3) == 0)
    check(call("stop", 9) == 0); reject(lambda: call("field", 9, 1))
    check(call("delete", 9) == 0)
    reject(lambda: call("rtc_field", 0))
    check(call("rtc_capture") == 0)
    count = len(calls)
    check([call("rtc_field", n) for n in range(7)] == [2026, 12, 1, 23, 59, 60, 999999] and len(calls) == count)
    reject(lambda: call("rtc_field", 7))
    options.psp_vtimer = None; reject(lambda: call("create"))
    after = {str(p): sha256(p) for p in paths}
    if before != after: raise RuntimeError("VTimer source changed during verification")
    report = {"schema": 1, "status": "passed", "cpp": native, "lua_checks": checks,
        "source_sha256_at_start": before, "source_changed_during_verification": [],
        "verification_fingerprint": {"schema": 1, "cache_eligible": True,
            "original_and_loaded_assets_sha256": before}, "evidence": str(evidence),
        "scope": "Actual production C++ timer class and Lua provider; injected boundary words plus a real steady-clock elapsed-time smoke check",
        "limitations": ["No display/VBlank event is synthesized", "No actual Android device timing or complete game acceptance"],
        "device_verified": False, "port_complete": False}
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    report = verify()
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="ascii")
    print(json.dumps({"status": report["status"], "cpp": report["cpp"], "lua_checks": report["lua_checks"]}))
    return report


if __name__ == "__main__": main()
