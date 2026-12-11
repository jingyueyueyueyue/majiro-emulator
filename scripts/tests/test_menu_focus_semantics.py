"""Replay menu input using the installed Lua 5.1 VM; no device or game writes."""
from __future__ import annotations

from datetime import datetime
import hashlib
import json
from pathlib import Path
import sys

from lupa.lua51 import LuaRuntime

ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / "player/runtime"
FIXED = BASE / "majiro_input.lua"

CASES = {
    "legacy_save_input_restore_keeps_pointer_sampling_valid": """
        setarea(1);setarea(2)
        poll({x=12,y=15});check()
        -- Production restore replaces fields in the captured input table.
        -- Older saves have no pointer-generation field.
        local old={x=12,y=15,pressed={},down={},buttons=0,
          held_buttons=0,debounce_mask=0,debounce_remaining=0,last_click=-100000}
        for key in pairs(state.input)do state.input[key]=nil end
        for key,value in pairs(old)do state.input[key]=value end
        poll({x=45,y=15,buttons=1});check();check()
        assert(state.input.buttons==0 and calls[#calls].offset==21)
        calls={};poll({pressed={[38]=true}});check();check();calls={}
        for _=1,20 do poll({});check() end
        assert(#calls==0 and thread.areas[1].inside,'old save resurrected navigation')
    """,
    "one_arrow_edge_cannot_cycle_menu_without_more_input": """
        setarea(1);setarea(2);thread.area_focus=1
        poll({pressed={[40]=true},down={[40]=true}});check()
        assert(thread.area_focus==2 and #calls==1)
        calls={}
        poll({pressed={},down={}})
        for _=1,30 do check() end
        assert(#calls==0,'released arrow replayed menu callbacks')
        assert(thread.area_focus==2 and thread.areas[2].inside)
        assert(call('$kb_read',{40})==0,'menu navigation did not consume its edge')
    """,
    "keyboard_handoff_keeps_target_across_leave_callback": """
        setarea(1);setarea(2)
        poll({x=12,y=15});check();calls={}
        poll({pressed={[40]=true}});check()
        assert(#calls==1 and calls[1].offset==30)
        calls={};check()
        assert(#calls==1 and calls[1].offset==11,'keyboard target lost after leave')
        calls={};poll({});check()
        assert(#calls==0 and thread.areas[2].inside,'stationary pointer stole keyboard focus')
        poll({x=13,y=15});check()
        assert(#calls==1 and calls[1].offset==31,'fresh pointer did not regain focus')
        calls={};check()
        assert(#calls==1 and calls[1].offset==10)
    """,
    "all_direction_edges_are_consumed_once": """
        for _,key in ipairs{37,38,39,40}do
          call('$areaevent_reset',{});setarea(1);setarea(2)
          poll({pressed={[key]=true}});check()
          local target=thread.area_focus
          calls={}
          for _=1,12 do check() end
          assert(#calls==0 and thread.area_focus==target,'direction edge replayed')
        end
    """,
    "pointer_click_reclaims_keyboard_focus_without_motion": """
        setarea(1);setarea(2);poll({x=12,y=15});check()
        poll({pressed={[40]=true}});check();check();calls={}
        poll({x=12,y=15,buttons=1});check();check()
        assert(thread.area_focus==1 and state.input.buttons==0)
        assert(calls[#calls].offset==20,'stationary pointer click confirmed keyboard item')
    """,
    "duplicate_hover_hash_uses_first_source_entry": """
        setarea(1)
        script.functions[#script.functions+1]={100,999}
        poll({x=12,y=13});check()
        assert(#calls==1 and calls[1].offset==10,'duplicate hover hash selected later entry')
    """,
    "duplicate_click_hash_uses_first_source_entry": """
        setarea(1)
        script.functions[#script.functions+1]={200,999}
        poll({x=12,y=13,buttons=1});check()
        assert(#calls==2 and calls[2].offset==20,'duplicate click hash selected later entry')
    """,
    "duplicate_leave_hash_uses_first_source_entry": """
        setarea(1);thread.areas[1].inside=true
        script.functions[#script.functions+1]={300,999}
        poll({x=1000,y=1000});check()
        assert(#calls==1 and calls[1].offset==30,'duplicate leave hash selected later entry')
    """,
    "duplicate_default_hash_uses_first_source_entry": """
        defaults();script.functions[#script.functions+1]={500,999}
        poll({buttons=2});check()
        assert(#calls==1 and calls[1].offset==50,'duplicate default hash selected later entry')
    """,
    "duplicate_keyboard_hash_uses_first_source_entry": """
        script.functions[#script.functions+1]={600,60}
        script.functions[#script.functions+1]={600,999}
        call('$areaevent_setdefault',{400,500,0,600})
        poll({x=12,y=13,pressed={[33]=true}});check()
        assert(#calls==1 and calls[1].offset==60,'duplicate keyboard hash selected later entry')
        assert(calls[1].args[1]==12 and calls[1].args[3]==1)
    """,
    "reset_clears_focus_then_enter": """
        setarea(1);setarea(2);thread.area_focus=2
        call('$areaevent_reset',{})
        defaults();poll({pressed={[13]=true}})
        check()
        assert(thread.area_focus==nil)
        assert(#calls==1 and calls[1].offset==40)
    """,
    "shrunk_menu_rejects_stale_focus": """
        setarea(1);thread.area_focus=8
        poll({pressed={[13]=true}});check()
        assert(thread.area_focus==1)
        assert(#calls==2 and calls[2].offset==20)
    """,
    "empty_menu_arrow_then_enter": """
        defaults();poll({pressed={[40]=true,[13]=true}});check()
        assert(thread.area_focus==nil)
        assert(#calls==1 and calls[1].offset==40)
    """,
    "empty_menu_up_then_enter": """
        defaults();poll({pressed={[38]=true,[13]=true}});check()
        assert(thread.area_focus==nil and #calls==1 and calls[1].offset==40)
    """,
    "empty_menu_without_default": """
        poll({pressed={[37]=true,[32]=true}});check()
        assert(#calls==0 and thread.area_focus==nil)
    """,
    "fractional_focus_is_invalid": """
        setarea(1);thread.area_focus=1.5
        poll({pressed={[13]=true}});check()
        assert(thread.area_focus==1 and #calls==2)
    """,
    "nan_focus_is_invalid": """
        setarea(1);thread.area_focus=0/0
        poll({pressed={[13]=true}});check()
        assert(thread.area_focus==1 and #calls==2)
    """,
    "focus_next_wraps": """
        setarea(1);setarea(2);thread.area_focus=2
        poll({pressed={[40]=true}});check()
        assert(thread.area_focus==1 and #calls==1)
    """,
    "focus_previous_wraps": """
        setarea(1);setarea(2);thread.area_focus=1
        poll({pressed={[38]=true}});check()
        assert(thread.area_focus==2 and #calls==1)
    """,
    "focused_enter_keeps_callback_order_and_types": """
        setarea(1);setarea(2);thread.area_focus=2
        poll({pressed={[13]=true}});check()
        assert(#calls==2 and calls[1].offset==11 and calls[2].offset==21)
        local args=calls[2].args
        assert(#args==5 and args[1]==2 and args[2]==40 and args[5]==30)
        assert(args._types[1]==0 and args._types[5]==0)
        assert(state.input.pressed[13]==nil)
    """,
    "pointer_hover_click_and_leave": """
        setarea(1);setarea(2)
        poll({x=12.75,y=13.5,buttons=1});check()
        assert(#calls==2 and calls[1].offset==10 and calls[2].offset==20)
        assert(state.input.x==12 and state.input.y==13 and state.input.buttons==0)
        calls={}
        poll({x=45.9,y=15.9,buttons=1});check()
        assert(#calls==1 and calls[1].offset==30)
        assert(state.input.buttons==1)
        calls={};check()
        assert(#calls==2 and calls[1].offset==11 and calls[2].offset==21)
        assert(state.input.buttons==0)
    """,
    "reverse_hover_handoff_preserves_confirmation": """
        setarea(1);setarea(2)
        thread.areas[2].inside=true
        poll({x=12,y=15,pressed={[13]=true}});check()
        assert(#calls==1 and calls[1].offset==31)
        assert(state.input.pressed[13]==true and not thread.areas[1].inside)
        calls={};check()
        assert(#calls==2 and calls[1].offset==10 and calls[2].offset==20)
        assert(state.input.pressed[13]==nil)
    """,
    "leave_without_callback_still_precedes_enter": """
        setarea(1);setarea(2)
        thread.areas[2].inside=true;thread.areas[2].args[7]=0
        poll({x=12,y=15});check()
        assert(#calls==0 and not thread.areas[1].inside)
        calls={};check()
        assert(#calls==1 and calls[1].offset==10)
    """,
    "right_click_uses_original_default_with_integer_coords": """
        setarea(1);defaults()
        poll({x=12.75,y=13.5,buttons=2});check()
        assert(#calls==2 and calls[2].offset==50)
        assert(#calls[2].args==2 and calls[2].args[1]==12 and calls[2].args[2]==13)
        assert(state.input.buttons==0)
    """,
    "cold_chapter_loads_its_pause_library": """
        chapter();options.resource_names={['pausemenu.mjo']=true}
        local loads=0
        MENU_LOADER=function(name)
          assert(name=='pausemenu.mjo');loads=loads+1
          return {name=name,functions={{3638675204,748}},code={}}
        end
        poll({buttons=2});check()
        assert(loads==1 and #calls==1 and calls[1].script=='pausemenu.mjo')
        assert(calls[1].offset==748 and #calls[1].args==0)
        assert(last_action.done.name=='chapter_menu_return')
        assert(last_action.done.defaults[2]==500 and last_action.done.save==true)
        assert(state.chapter_menu_active and not state.settings.save)
        assert(state.input.buttons==0 and #thread.areas==0)
    """,
    "warm_chapter_reuses_loaded_pause_library": """
        chapter()
        vm.scripts['pausemenu.mjo']={
          name='pausemenu.mjo',functions={{3638675204,748}},code={}}
        poll({buttons=2});check()
        assert(#calls==1 and calls[1].script=='pausemenu.mjo' and calls[1].offset==748)
        assert(last_action.done.name=='chapter_menu_return')
    """,
    "chapter_without_pause_library_uses_source_default": """
        chapter();options.resource_names={}
        poll({x=12.75,y=13.5,buttons=2});check()
        assert(#calls==1 and calls[1].script=='buttonmenu.mjo' and calls[1].offset==50)
        assert(calls[1].args[1]==12 and calls[1].args[2]==13)
        assert(not state.chapter_menu_active and state.settings.save==true)
        assert(last_action.done.name=='input_return' and thread.area_defaults[2]==500)
    """,
    "different_pause_library_keeps_source_callback": """
        chapter();options.resource_names={['pausemenu.mjo']=true}
        MENU_LOADER=function(name)return {name=name,functions={{123,90}},code={}}end
        vm.functions[3638675204]={script={name='unrelated.mjo'},offset=999}
        poll({buttons=2});check()
        assert(#calls==1 and calls[1].script=='buttonmenu.mjo' and calls[1].offset==50)
        assert(not state.chapter_menu_active and state.settings.save==true)
    """,
    "nested_chapter_menu_keeps_source_callback": """
        chapter();options.resource_names={['pausemenu.mjo']=true}
        state.chapter_menu_active=true
        poll({buttons=2});check()
        assert(#calls==1 and calls[1].offset==50 and last_action.done.name=='input_return')
    """,
    "ordinary_menu_does_not_load_chapter_library": """
        defaults();options.resource_names={['pausemenu.mjo']=true}
        poll({buttons=2});check()
        assert(#calls==1 and calls[1].offset==50 and not state.chapter_menu_active)
    """,
    "chapter_left_click_keeps_source_callback": """
        chapter();options.resource_names={['pausemenu.mjo']=true}
        poll({buttons=1});check()
        assert(#calls==1 and calls[1].offset==40 and not state.chapter_menu_active)
    """,
    "declared_broken_pause_library_remains_an_error": """
        chapter();options.resource_names={['pausemenu.mjo']=true}
        MENU_LOADER=function()error('invalid pause library fixture')end
        poll({buttons=2})
        local ok,err=pcall(check)
        assert(not ok and tostring(err):find('invalid pause library fixture',1,true))
        assert(not state.chapter_menu_active and state.settings.save==true)
    """,
    "mouse_disabled_cannot_inject_callback": """
        setarea(1);defaults();state.settings.mouse=false
        poll({buttons=2,pressed={[13]=true}});check()
        assert(#calls==0 and state.input.buttons==0 and next(state.input.pressed)==nil)
    """,
    "keyboard_disabled_cannot_confirm": """
        setarea(1);state.settings.keyboard_disabled=true
        poll({pressed={[13]=true}});check()
        assert(#calls==0)
    """,
    "unresolved_callback_stays_an_error": """
        setarea(1)
        thread.areas[1].args[8]=999999
        poll({x=12,y=13,buttons=1})
        local ok,err=pcall(check)
        assert(not ok and tostring(err):find('area callback not present',1,true))
    """,
    "menu_focus_is_per_thread": """
        setarea(1);thread.area_focus=1
        vm.threads[2]={id=2,areas={},area_focus=9}
        vm.thread_id=2
        call('$areaevent_reset',{})
        assert(vm.threads[1].area_focus==1 and vm.threads[2].area_focus==nil)
    """,
}

HARNESS = r"""
local define_map={}
local state={settings={mouse=true},reading_wait=false}
local calls={}
local last_action
local options={now=function()return 1000 end}
local vm_module=assert(loadstring(VM_SOURCE))()
local vm=vm_module.new{
  loader=function(name)
    if MENU_LOADER then return MENU_LOADER(name)end
    error('unexpected loader')
  end,
  opcodes={},syscall=function()error('unexpected syscall')end,
}
local script={name='recall_menu_fixture.mjo',functions={}}
for i=1,2 do
  script.functions[#script.functions+1]={100+i-1,10+i-1}
  script.functions[#script.functions+1]={200+i-1,20+i-1}
  script.functions[#script.functions+1]={300+i-1,30+i-1}
end
script.functions[#script.functions+1]={400,40}
script.functions[#script.functions+1]={500,50}
vm.scripts[script.name]=script
vm.frames[1]={script=script,args={},locals={},system={}}
local thread=vm.threads[1]
-- Capture only the dispatcher boundary. Argument copying and failure reporting
-- are the installed VM implementations, including their type metadata.
vm.resume=function(self,action)
  assert(action.kind=='sequence')
  last_action=action
  for _,call in ipairs(action.calls)do calls[#calls+1]=call end
end
local module=assert(loadstring(INPUT_SOURCE))()
local input=module.install(function(name,fn)define_map[name]=fn end,state,options)
local function call(name,args)return assert(define_map[name])(vm,args,false)end
local function poll(event)input.sample(event)end
local function check()call('$areaevent_check',{})end
local function defaults()call('$areaevent_setdefault',{400,500})end
local function chapter()
  script.name='buttonmenu.mjo';vm.scripts[script.name]=script
  vm.frames[2]=vm.frames[1]
  vm.frames[1]={script={name='sub_title_yura.mjo'}}
  state.settings.save=true;state.settings.save_menu=true;state.next_sprite=100
  defaults()
end
local function setarea(index)
  local args={index,10+(index-1)*30,10,25,30,100+index-1,300+index-1,200+index-1}
  args._types={0,0,0,0,0,0,0,0}
  call('$areaevent_set',args)
end
"""


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_case(source: Path, case: str) -> dict:
    lua = LuaRuntime(unpack_returned_tuples=True)
    lua.globals()["VM_SOURCE"] = (BASE / "majiro_vm.lua").read_text(encoding="utf8")
    lua.globals()["INPUT_SOURCE"] = source.read_text(encoding="utf8")
    try:
        lua.execute(HARNESS + "\n" + CASES[case])
    except Exception as error:
        # Test fixtures have no game dialogue, preferences or API configuration.
        return {"case": case, "passed": False, "error": str(error).splitlines()[0]}
    return {"case": case, "passed": True}


def main() -> int:
    results = [run_case(FIXED, name) for name in CASES]
    passed = all(row["passed"] for row in results)
    report = {"status": "passed" if passed else "failed", "cases": results,
              "device_accessed": False, "runtime_sha256": sha(FIXED),
              "scope": "real production Lua 5.1 input and VM; synthetic menu callbacks"}
    folder = ROOT / "reports"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "menu_focus_semantics_tests.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf8")
    print(f"Production menu focus: {sum(row['passed'] for row in results)}/{len(results)} passed")
    return not passed


if __name__ == "__main__":
    sys.exit(main())
