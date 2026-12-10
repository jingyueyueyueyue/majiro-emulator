"""Exercise production area dispatch with compact directories and legacy rows."""
from __future__ import annotations

import argparse
from importlib import import_module
import json
from pathlib import Path

from test_menu_focus_semantics import HARNESS, CASES, BASE


COMPACT = r'''
local function compact(value)
  local order={}
  for i,row in ipairs(value.functions)do order[i]={row[1],row[2],i}end
  table.sort(order,function(a,b)return a[1]<b[1]or a[1]==b[1]and a[3]<b[3]end)
  local function u32(n)
    return string.char(n%256,math.floor(n/256)%256,
      math.floor(n/65536)%256,math.floor(n/16777216)%256)
  end
  local bytes={}
  for i,row in ipairs(order)do bytes[i]=u32(row[1])..u32(row[2])end
  value.function_directory=table.concat(bytes);value.functions=nil
  value.code=value.code or{};value.main=value.main or 0
  local loader=vm.loader
  vm.loader=function(name)if name==value.name then return value end;return loader(name)end
  vm.scripts[value.name]=nil
  return vm:load(value.name)
end
'''

COMPACT_CASES = {
    "hover": "setarea(1);script=compact(script);poll({x=12,y=15});check();assert(#calls==1 and calls[1].offset==10)",
    "click": "setarea(1);script=compact(script);poll({x=12,y=15,buttons=1});check();assert(#calls==2 and calls[2].offset==20)",
    "leave": "setarea(1);thread.areas[1].inside=true;script=compact(script);poll({x=1000,y=1000});check();assert(#calls==1 and calls[1].offset==30)",
    "left_default": "defaults();script=compact(script);poll({buttons=1});check();assert(#calls==1 and calls[1].offset==40)",
    "right_default": "defaults();script=compact(script);poll({buttons=2});check();assert(#calls==1 and calls[1].offset==50)",
    "keyboard": "call('$areaevent_setdefault',{0,0,0,400});script=compact(script);poll({pressed={[33]=true}});check();assert(#calls==1 and calls[1].offset==40 and calls[1].args[3]==1)",
    "duplicate_first": "script.functions[#script.functions+1]={200,999};setarea(1);script=compact(script);poll({x=12,y=15,buttons=1});check();assert(calls[2].offset==20)",
    "zero_offset": "script.functions={{400,0}};defaults();script=compact(script);poll({buttons=1});check();assert(#calls==1 and calls[1].offset==0)",
    "unsigned_hash": "script.functions={{4294967295,60}};call('$areaevent_setdefault',{-1,0});script=compact(script);poll({buttons=1});check();assert(calls[1].offset==60)",
    "missing_callback_error": "defaults();script.functions={};script=compact(script);poll({buttons=1});local ok,why=pcall(check);assert(not ok and tostring(why):find('area callback not present',1,true))",
    "local_owner": "defaults();script.functions={};script=compact(script);vm.functions[400]={script={name='other.mjo'},offset=99};poll({buttons=1});local ok,why=pcall(check);assert(not ok and tostring(why):find('area callback not present',1,true))",
    "chapter": "chapter();script=compact(script);vm.scripts['pausemenu.mjo']=compact{name='pausemenu.mjo',functions={{3638675204,748}}};poll({buttons=2});check();assert(#calls==1 and calls[1].offset==748 and last_action.done.name=='chapter_menu_return')",
    "chapter_missing_local": "chapter();script=compact(script);vm.scripts['pausemenu.mjo']=compact{name='pausemenu.mjo',functions={{123,748}}};vm.functions[3638675204]={script={name='other.mjo'},offset=99};poll({buttons=2});check();assert(#calls==1 and calls[1].offset==50 and not state.chapter_menu_active)",
    "no_input": "script=compact(script);poll({});check();assert(#calls==0)",
}

CALLS = r'''
local options={modules=MODULES,names=assert(loadstring(NAMES_SOURCE))(),now=function()return 0 end}
for _,key in ipairs{'config_files','config_lines','environment','resource_names','image_metadata','movies'}do options[key]={}end
local system=assert(loadstring(SYSCALL_SOURCE))().new(options)
local hash=system.strings.hash('entry@GLOBAL')
local rows=MISSING and{}or{{hash,0},{hash,999}}
local target=compact{name='callee.mjo',functions=rows}
if FALLBACK then vm.functions[hash]={script=script,offset=77}end
local entered
vm.enter=function(self,owner,offset,args,wants)entered={script=owner,offset=offset,args=args,wants=wants}end
local args={'callee',NAMED and'entry@GLOBAL'or hash,11,7}
args._types={2,NAMED and 2 or 0,0,0}
local ok,why=pcall(function()system.providers[NAMED and'$call_sub_str'or'$call_sub'](vm,args,true)end)
if MISSING and not FALLBACK then
  assert(not ok and tostring(why):find('function missing',1,true))
else
  assert(ok,tostring(why));assert(entered)
  assert(entered.script==(MISSING and script or target))
  assert(entered.offset==(MISSING and 77 or 0)and entered.wants)
  assert(#entered.args==2 and entered.args[1]==11 and entered.args[2]==7)
  assert(entered.args._types[1]==0 and entered.args._types[2]==0)
end
assert(target.functions==nil,'lookup must not materialize compact function rows')
'''


def verify(runtime: Path = BASE, input_source: str | None = None) -> dict:
    source = input_source or (runtime / 'majiro_input.lua').read_text('utf8')
    records = []
    for kind in ('lua51', 'luajit21'):
        for representation, cases in (('legacy', CASES), ('compact', COMPACT_CASES)):
            for name, body in cases.items():
                lua = import_module('lupa.' + kind).LuaRuntime(unpack_returned_tuples=True)
                lua.globals().VM_SOURCE = (runtime / 'majiro_vm.lua').read_text('utf8')
                lua.globals().INPUT_SOURCE = source
                row = {'runtime': kind, 'representation': representation, 'case': name}
                try:
                    lua.execute(HARNESS + (COMPACT if representation == 'compact' else '') + body)
                    row['status'] = 'passed'
                except Exception as error:
                    row.update(status='failed', error=str(error).splitlines()[0])
                records.append(row)
        for named in (False, True):
            for missing, fallback in ((False, False), (False, True), (True, True), (True, False)):
                lua = import_module('lupa.' + kind).LuaRuntime(unpack_returned_tuples=True)
                lua.globals().VM_SOURCE = (runtime / 'majiro_vm.lua').read_text('utf8')
                lua.globals().INPUT_SOURCE = source
                lua.globals().SYSCALL_SOURCE = (runtime / 'majiro_syscalls.lua').read_text('utf8')
                names = runtime.parent / 'scripts/syscall_names.lua'
                if not names.is_file():
                    names = runtime.parent / 'tables/syscall_names.lua'
                lua.globals().NAMES_SOURCE = names.read_text('utf8')
                def module(name):
                    candidates = (runtime.parent / name, runtime / Path(name).name,
                                  runtime.parent / 'tables' / Path(name).name,
                                  runtime.parent.parent / name)
                    path = next(p for p in candidates if p.is_file())
                    return lua.execute(path.read_text('utf8'))
                lua.globals().MODULES = module
                lua.globals().NAMED, lua.globals().MISSING, lua.globals().FALLBACK = named, missing, fallback
                row = {'runtime': kind, 'representation': 'compact', 'case': f'call_sub_named_{named}_missing_{missing}_fallback_{fallback}'}
                try:
                    lua.execute(HARNESS + COMPACT + CALLS)
                    row['status'] = 'passed'
                except Exception as error:
                    row.update(status='failed', error=str(error).splitlines()[0])
                records.append(row)
    return {'status': 'passed' if all(r['status'] == 'passed' for r in records) else 'failed',
            'cases': records, 'passed': sum(r['status'] == 'passed' for r in records), 'total': len(records),
            'scope': 'Real VM:load indexes compact directories without functions rows; production input dispatch; captured continuation boundary'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path, default=BASE)
    parser.add_argument('--input-source', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    report = verify(args.runtime, args.input_source.read_text('utf8') if args.input_source else None)
    if args.output:
        args.output.write_text(json.dumps(report, indent=2) + '\n', 'utf8')
    print(json.dumps({k: v for k, v in report.items() if k != 'cases'}))
    return int(report['status'] != 'passed')


if __name__ == '__main__':
    raise SystemExit(main())
