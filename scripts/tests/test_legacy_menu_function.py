"""Exercise the explicit portable menu policy against the real legacy script."""
from pathlib import Path
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part)
                for part in ("tests", "convert")]
from lua_bridge import create_lua
from lupa.luajit21 import LuaRuntime as LuaJITRuntime
from majiro_arc import Archive
from majiro_mjo import Script
from port_common import ROOT, archive_dir, lua_value, read_json, sha256, timestamp, write_json

WORKSPACE = ROOT.parents[1]
MISSING = 0xF084921E
SETTER = 0x50E31171
MODE = 0xCC301D5F
MENU_SHA256 = "394aa3b348de6b441f79fcefada11868393cd5fc890b019edd8b25ba2e6dc699"

HARNESS = r"""
local missing,setter,mode=0xf084921e,0x50e31171,0xcc301d5f
function make(opts)
  opts=opts or {}
  local function caller(name,original)
    return {name=name,source_sha256='menu-policy-caller-v1',main=0,
      functions=original and {{missing,100}} or {},
      code={{0,opts.opcode or 0x810,missing,0,0},{12,0x191},
        {14,0x800,0},{20,0x82b},
        {100,0x836,{}},{104,0x800,9},{110,0x210,32,mode,-1},
        {120,0x800,37},{126,0x82b}}}
  end
  local function loader(name)
    if name=='caller.mjo'then return caller(name,opts.original)end
    if name=='original.mjo'then return caller(name,true)end
    assert(name=='menu.mjo')
    local source=MENU_FACTORY()
    if opts.target=='missing'then
      local functions={}
      for _,fn in ipairs(source.functions)do
        if fn[1]~=setter then functions[#functions+1]=fn end
      end
      source.functions=functions
    elseif opts.target=='broken'then
      -- Fault injection verifies that errors in the delegated source propagate.
      source.source_sha256='invalid-setter-fixture'
      source.functions={{setter,0}};source.main=0
      source.code={{0,0x836,{2}},{6,0x800,0},{12,0x82b}}
    end
    return source
  end
  local v=VM_MODULE.new{opcodes=OPCODES,loader=loader,
    syscall=function(vm)vm:fail('unexpected syscall in menu policy test')end}
  v:begin('caller.mjo');v:load('menu.mjo')
  if opts.external_original then v:load('original.mjo')end
  v.globals[1][mode]=opts.mode or 2
  v:push(73,0)
  return v
end
function finish_child(v,depth)
  for _=1,32 do
    if #v.frames==depth then return end
    v:step()
  end
  error('menu setter did not return within its instruction budget')
end
function expect_error(v,fn,reason)
  local ok,why=pcall(fn)
  assert(not ok and tostring(why):find(reason,1,true),tostring(why))
  assert(v.status=='blocked' and v.problem.reason:find(reason,1,true))
end
"""

CASES = {
    "original_menu_callp_1_to_default": r"""
      local v=make{mode=1};local menu=v.scripts['menu.mjo']
      v:enter(menu,18138,{},false);v:step()
      assert(#v.frames==3 and v:frame().script==menu)
      assert(v:frame().entry_offset==1960 and v:frame().args[1]==0)
      finish_child(v,2)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1 and v.stack[1]==73)
    """,
    "original_menu_callp_2_to_default": r"""
      local v=make{mode=2};v:enter(v.scripts['menu.mjo'],18138,{},false)
      v:step();finish_child(v,2)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1)
    """,
    "call_keeps_result_and_parent_stack": r"""
      local v=make{opcode=0x80f};v:step()
      assert(v:frame().wants_result and v:frame().args[1]==0 and v:frame().arg_types[1]==0)
      finish_child(v,1)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==2 and v.stack[1]==73 and v.stack[2]==0)
    """,
    "callp_discards_result": r"""
      local v=make{opcode=0x810};v:step();finish_child(v,1)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1 and v.stack[1]==73)
    """,
    "host_empty_table_arguments": r"""
      local v=make();v:call(0xf084921e,{},false);finish_child(v,1)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1)
    """,
    "host_nil_arguments": r"""
      local v=make();v:call(0xf084921e,nil,false);finish_child(v,1)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1)
    """,
    "signed_hash_and_numeric_zero_arguments": r"""
      local v=make();v:call(0xf084921e-4294967296,0,false);finish_child(v,1)
      assert(v.globals[1][0xcc301d5f]==0 and #v.stack==1)
    """,
    "existing_local_definition_has_priority": r"""
      local v=make{original=true};v:step()
      assert(v:frame().script.name=='caller.mjo' and v:frame().entry_offset==100)
      finish_child(v,1);assert(v.globals[1][0xcc301d5f]==9 and #v.stack==1)
    """,
    "existing_global_definition_has_priority": r"""
      local v=make{external_original=true};v:call(0xf084921e,{},true)
      assert(v:frame().script.name=='original.mjo' and v:frame().entry_offset==100)
      finish_child(v,1);assert(v.globals[1][0xcc301d5f]==9 and v.stack[2]==37)
    """,
    "existing_definition_without_setter_or_zero_arg_policy": r"""
      local v=make{original=true,target='missing'};v:call(0xf084921e,{5},true)
      finish_child(v,1);assert(v.globals[1][0xcc301d5f]==9 and v.stack[2]==37)
    """,
    "wrong_numeric_argument_count": r"""
      local v=make();expect_error(v,function()v:call(0xf084921e,1,false)end,'requires 0 arguments')
      assert(#v.frames==1 and #v.stack==1 and v.stack[1]==73 and v.globals[1][0xcc301d5f]==2)
    """,
    "wrong_table_argument_count": r"""
      local v=make();expect_error(v,function()v:call(0xf084921e,{1},false)end,'requires 0 arguments')
      assert(#v.frames==1 and #v.stack==1 and v.globals[1][0xcc301d5f]==2)
    """,
    "invalid_argument_container": r"""
      local v=make();expect_error(v,function()v:call(0xf084921e,'',false)end,'requires 0 arguments')
      assert(#v.frames==1 and v.globals[1][0xcc301d5f]==2)
    """,
    "negative_argument_count": r"""
      local v=make();expect_error(v,function()v:call(0xf084921e,-1,false)end,'requires 0 arguments')
      assert(#v.frames==1 and #v.stack==1)
    """,
    "missing_real_setter_still_fails": r"""
      local v=make{target='missing'}
      expect_error(v,function()v:call(0xf084921e,{},false)end,'unresolved function f084921e')
      assert(#v.frames==1 and v.globals[1][0xcc301d5f]==2)
    """,
    "unrelated_unknown_function_still_fails": r"""
      local v=make()
      expect_error(v,function()v:call(0xdeadbeef,{},false)end,'unresolved function deadbeef')
      assert(#v.frames==1 and v.globals[1][0xcc301d5f]==2)
    """,
    "delegated_source_errors_are_preserved": r"""
      local v=make{target='broken'};v:call(0xf084921e,{},false)
      expect_error(v,function()v:step()end,'argument type mismatch at 1: expected 2, got 0')
      assert(v.problem.script=='menu.mjo' and v.globals[1][0xcc301d5f]==2)
    """,
    "function_continuation_runs_once": r"""
      local v=make();local count=0
      v:call(0xf084921e,{},false,function(vm,result)
        count=count+1;assert(vm==v and result==0)
      end)
      finish_child(v,1);assert(count==1 and #v.stack==1 and v.globals[1][0xcc301d5f]==0)
      v:step();assert(count==1)
    """,
    "checkpoint_at_real_setter_entry": r"""
      local v=make();v:call(0xf084921e,{},true,{kind='push',wants=true})
      local saved=CODEC.decode(CODEC.encode(v:export_state()))
      local top=saved.threads[1].frames[2]
      assert(#saved.threads[1].frames==2 and top.script=='menu.mjo')
      assert(top.offset==1960 and top.entry_offset==1960 and top.args[1]==0 and top.arg_types[1]==0)
      local restored=make();restored:import_state(saved);finish_child(restored,1)
      assert(restored.globals[1][0xcc301d5f]==0 and #restored.stack==3)
      assert(restored.stack[1]==73 and restored.stack[2]==0 and restored.stack[3]==0)
      assert(v.globals[1][0xcc301d5f]==2 and #v.frames==2)
    """,
    "checkpoint_in_real_setter_body": r"""
      local v=make();v:call(0xf084921e,{},false,{kind='push',wants=true})
      for _=1,4 do v:step()end
      local saved=CODEC.decode(CODEC.encode(v:export_state()))
      local top=saved.threads[1].frames[2]
      assert(top.script=='menu.mjo' and top.entry_offset==1960 and top.offset>1960)
      local restored=make();restored:import_state(saved);finish_child(restored,1)
      assert(restored.globals[1][0xcc301d5f]==0 and #restored.stack==2)
      assert(restored.stack[1]==73 and restored.stack[2]==0 and v.globals[1][0xcc301d5f]==2)
    """,
    "fallback_metadata_describes_policy_limit": r"""
      local policy=VM_MODULE.script_function_fallbacks[0xf084921e]
      assert(policy.name=='$set_syson_select@MENU' and policy.argc==0)
      assert(policy.target_hash==0x50e31171 and policy.target_args[1]==0)
      assert(policy.scope=='ordinary_call_only' and policy.original_equivalence_proven==false)
    """,
}


def main():
    folder = archive_dir("legacy_menu_function")
    manifest = read_json(WORKSPACE / "localization/katahane/classic/manifest.json")
    game = Path(manifest["game"])
    if not (game / "scenario.arc").is_file():
        game = WORKSPACE / "games/MajiroGames" / game.name
    archive = Archive(game / "scenario.arc")
    member = next(row for row in archive.members if row.name.casefold() == "menu.mjo")
    script = Script("menu.mjo", member.read())
    assert script.sha256 == MENU_SHA256, "legacy source changed; re-audit the portable policy"
    assert (SETTER, 1960) in script.functions
    assert all(row[0] != MISSING for row in script.functions)
    original_call = next(row for row in script.instructions if row.offset == 18138)
    assert original_call.name == "callp" and original_call.operands == (MISSING, 0, 0)
    sources = (
        ROOT / "player/runtime/majiro_vm.lua",
        WORKSPACE / "Shiori/engine-majiro/src/main/assets/runtime/majiro_vm.lua",
    )
    assert sources[0].read_bytes() == sources[1].read_bytes(), "Shiori VM copy is out of sync"
    report = {"timestamp": timestamp(), "status": "running", "cases": [],
              "device_accessed": False, "source_mjo_sha256": script.sha256,
              "missing_function": "f084921e", "real_setter": "50e31171",
              "policy": "selection right-click returns to the default system menu via the real setter(0)",
              "original_equivalence_proven": False,
              "evidence": str(folder.relative_to(ROOT))}
    try:
        for language, factory in (("lua51", create_lua),
                                  ("luajit21", lambda: LuaJITRuntime(unpack_returned_tuples=True))):
            for source in sources:
                lua = factory()
                lua.globals()["VM_MODULE"] = lua.execute(source.read_text("utf8"))
                lua.globals()["OPCODES"] = lua.execute((ROOT / "player/tables/opcodes.lua").read_text("utf8"))
                lua.globals()["CODEC"] = lua.execute((ROOT / "player/runtime/majiro_codec.lua").read_text("utf8"))
                lua.execute("function MENU_FACTORY() return " + lua_value(script.runtime_data()) + " end")
                lua.execute(HARNESS)
                for name, code in CASES.items():
                    lua.execute(code)
                    report["cases"].append({"runtime": str(source.relative_to(WORKSPACE)),
                                            "lua_engine": language, "vm_sha256": sha256(source),
                                            "case": name, "status": "passed"})
        report["status"] = "passed"
    except Exception as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/legacy_menu_function_tests.json", report)
    print(f"Legacy menu policy: {len(report['cases'])} real-source, resolution and checkpoint cases passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
