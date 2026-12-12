"""Execute real syscall opcodes so helper diagnostics cannot masquerade as deferral."""
from pathlib import Path
import json
import struct
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part)
                for part in ("tests", "convert")]
from audit_player_semantics import call_preflight, directory_sample, registered_providers
from native_pixels import Pixels
from port_common import ROOT, archive_dir, sha256, timestamp, write_json


def preflight_checks(folder, names, providers, module):
    games = json.loads((ROOT / "reports/majiro_samples.json").read_text("utf8"))["games"]
    inventory = call_preflight(games, dict(names.items()), providers)
    summary = inventory["summary"]
    hashes = {key for game in games for key in game["syscalls"]}
    parsed = sum(row["status"] == "parsed" for game in games for row in game["scripts"])
    sites = sum(game["opcodes"].get(op, 0) for game in games for op in ("syscall", "syscallp"))
    assert games and hashes and parsed and sites
    assert (summary["games"], summary["parsed_scripts"], summary["syscall_hashes"],
            summary["syscall_sites"]) == (len(games), parsed, len(hashes), sites), summary
    assert summary["parse_errors"] == sum(len(game["scripts"]) for game in games) - parsed
    expected = {key for game in games for key in game["syscalls"]
                if int(key, 16) not in providers and names[int(key, 16)] not in providers}
    assert set(inventory["missing_syscalls"]) == expected
    write_json(folder / "indexed_preflight.json", inventory)

    def script(body, functions=()):
        directory = b"".join(struct.pack("<II", hash_, 0) for hash_ in functions)
        return (b"MajiroObjV1.000\0" + struct.pack("<III", 0, 0, len(functions)) +
                directory + struct.pack("<I", len(body)) + body)

    def call(hash_, argc):
        return struct.pack("<HIIH", 0x810, hash_, 0, argc)

    fallback = dict(module["script_function_fallbacks"].items())
    cases = folder / "preflight"
    cases.mkdir()
    body = b"".join(struct.pack("<HIH", 0x834, key, 2) for key in (1, 2, 3))
    body += call(0xf084921e, 0) + call(0xf084921e, 1) + call(0xf45068e9, 1) + call(0x3d584fd7, 1)
    (cases / "main.mjo").write_bytes(script(body + struct.pack("<H", 0x82b)))
    (cases / "broken.mjo").write_bytes(script(b"\xff\xff"))

    def scan():
        return call_preflight([directory_sample(cases)], {1: "wrong", 2: "named"},
                              {1: {}, "named": {}}, deep=True, fallbacks=fallback)["samples"][0]

    missing = scan()
    assert not missing["compatibility_calls"] and len(missing["unresolved_calls"]) == 4
    assert [gap["hash"] for gap in missing["missing_syscalls"]] == ["00000003"]
    signature = missing["missing_syscalls"][0]["signatures"][0]
    assert signature["argc"] == 2 and signature["examples"][0]["offset"] == 16
    assert [error["script"] for error in missing["parse_errors"]] == ["broken.mjo"]
    (cases / "setter.mjo").write_bytes(script(struct.pack("<H", 0x82b), [0x50e31171]))
    resolved = scan()
    assert [(row["hash"], row["argc"]) for row in resolved["compatibility_calls"]] == [("f084921e", 0)]
    assert {row["hash"] for row in resolved["unresolved_calls"]} == {"f084921e", "f45068e9", "3d584fd7"}
    (cases / "original.mjo").write_bytes(script(struct.pack("<H", 0x82b), [0xf084921e]))
    original = scan()
    assert not original["compatibility_calls"] and len(original["unresolved_calls"]) == 2
    # The ARC adds a distinct signature and a second occurrence of a loose
    # hash after a non-CP932 text operand. Neither source may hide the other.
    code = struct.pack("<HH", 0x840, 2) + b"\x81\0"
    code += struct.pack("<HIHHIH", 0x834, 3, 2, 0x835, 4, 1)
    data = script(code + struct.pack("<H", 0x82b))
    name = b"mixed.mjo\0"
    at = 40 + len(name)
    header = b"MajiroArcV2.000\0" + struct.pack("<IIIIII", 1, 40, at, 0, at, len(data))
    (cases / "mixed.arc").write_bytes(header + name + data)
    mixed = scan()
    assert mixed["parsed_scripts"] == 4 and mixed["syscall_sites"] == 5
    assert [(gap["hash"], gap["count"]) for gap in mixed["missing_syscalls"]] == [
        ("00000003", 2), ("00000004", 1)]
    examples = mixed["missing_syscalls"][0]["signatures"][0]["examples"]
    assert {row["archive"] for row in examples} == {"mixed.arc", "loose"}
    gone = directory_sample(cases)
    gone["loose_files"].append(cases / "unavailable.mjo")
    errors = call_preflight([gone], {}, {}, deep=True)["samples"][0]["parse_errors"]
    assert {row["script"] for row in errors} == {"broken.mjo", "unavailable.mjo"}
    return summary


def main():
    folder = archive_dir("syscall_result_contract")
    native = Pixels()
    assert native("create 1 2 2 0") == "OK"
    assert native("fill 1 0 0 2 2 773834") == "OK"
    lua, names, providers, system = registered_providers(overrides={
        "graphics": native, "service": lambda action, value: "1041"})
    module = lua.execute((ROOT / "player/runtime/majiro_vm.lua").read_text("utf8"))
    preflight = preflight_checks(folder, names, providers, module)
    ops = lua.execute((ROOT / "player/tables/opcodes.lua").read_text("utf8"))
    hashes = {name: hash_ for hash_, name in names.items()}
    execute = lua.eval("""function(mod,ops,system,hash,args)
      local code={};local at=0
      for i=#args,1,-1 do code[#code+1]={at,0x800,args[i]};at=at+6 end
      code[#code+1]={at,0x834,hash,#args};at=at+8
      code[#code+1]={at,0x80f,123,0,1};at=at+12
      code[#code+1]={at,0x1b0,32,999,-1};at=at+10
      code[#code+1]={at,0x800,0};code[#code+1]={at+6,0x82b}
      code[#code+1]={1000,0x802,96,1,-2};code[#code+1]={1010,0x82b}
      local script={name='syscall-result.mjo',main=0,functions={{123,1000}},code=code}
      local vm=mod.new{loader=function()return script end,opcodes=ops,syscall=system.invoke}
      vm:begin(script.name);assert(vm:run(100)=='finished')
      return vm.globals[1][999]
    end""")
    for name, hash_, args, expected in (("$grp_point_get", hashes["$grp_point_get"], [1, 0, 0], 773834),
                                       ("system_lcid", 0xf66cd6ea, [], 1041)):
        actual = execute(module, ops, system, hash_, lua.table_from(args))
        assert actual == expected, (name, actual, expected)
    failures = lua.eval("""function(mod,ops,system)
      local cases=0
      local function check(opcode,kind,reason)
        local call={10,opcode,0xdeadbeef,1}
        if opcode==0x80f or opcode==0x810 then call[4]=0;call[5]=1 end
        local script={name='missing.mjo',main=0,functions={},
          code={{0,0x83a,79},{4,0x800,3},call,{22,0x82b}}}
        local vm=mod.new{loader=function()return script end,opcodes=ops,syscall=system.invoke}
        vm:begin(script.name)
        local ok,why=pcall(vm.run,vm,100)
        local p=vm.problem
        assert(not ok and vm.status=='blocked' and p.reason:find(reason,1,true),tostring(why))
        assert(p.script==script.name and p.offset==10 and p.line==79 and p.thread==1)
        assert(p.hash==0xdeadbeef and p.argc==1 and p.call_type==kind)
        assert(why:find('thread=1',1,true) and why:find('hash=deadbeef',1,true))
        cases=cases+1
      end
      check(0x834,'syscall','unimplemented syscall')
      check(0x835,'syscallp','unimplemented syscall')
      check(0x80f,'call','unresolved function')
      check(0x810,'callp','unresolved function')
      local script={name='event.mjo',main=0,functions={},code={{0,0x82b}}}
      local vm=mod.new{loader=function()return script end,opcodes=ops,syscall=system.invoke}
      vm:begin(script.name)
      local ok=pcall(system.providers['$event_hook'],vm,{'fixture',0xdeadbeef})
      assert(not ok and vm.problem.reason=='event function missing' and vm.problem.call_type=='event_hook')
      assert(vm.problem.hash==0xdeadbeef and vm.problem.argc==2)
      return cases+1
    end""")(module, ops, system)
    report = {"status": "passed", "timestamp": timestamp(), "checks": 2 + failures,
              "failure_diagnostics": failures, "indexed_preflight": preflight,
              "scope": "production providers, native pixels, syscall return followed by CALL argument use",
              "source_sha256": sha256(ROOT / "player/runtime/majiro_syscalls.lua"),
              "device_accessed": False, "evidence": str(folder.relative_to(ROOT))}
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/syscall_result_contract_tests.json", report)
    print("Syscall result contract: point query and locale pass values to a real following CALL")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
