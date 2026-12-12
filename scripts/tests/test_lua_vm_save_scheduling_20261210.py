"""Targeted Lua/VM/save scheduling checks and desktop A/B microbenchmarks."""
from __future__ import annotations

import hashlib
import importlib
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import time

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("convert", "build")]
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from player_paths import player_path
from build_player_core import msvc_environment
from majiro_mjo import opcode_table
from test_p0_lua_performance import BOOT_STUBS


def module(lua, name):
    return lua.execute(player_path(name).read_text(encoding="utf8"))


def make_system(lua, **overrides):
    loads = {}

    def load(name):
        loads[name] = loads.get(name, 0) + 1
        return module(lua, name)

    options = lua.table_from({
        "names": module(lua, "resources/scripts/syscall_names.lua"),
        "width": 1280, "height": 720, "modules": load,
        "source_identity": "scheduling-fixture", "now": lambda: 0,
        "cp932": lambda text: text.encode("cp932"),
    })
    for key in ("config_files", "config_lines", "environment", "resource_names", "image_metadata", "movies"):
        options[key] = lua.table()
    for key, value in overrides.items():
        options[key] = value
    system = module(lua, "runtime/majiro_syscalls.lua")["new"](options)
    return system, loads


def lua_checks(flavor):
    lua = importlib.import_module("lupa." + flavor).LuaRuntime(unpack_returned_tuples=True)
    for name, global_name in (("majiro_text.lua", "TEXT"), ("majiro_console.lua", "CONSOLE"),
                              ("majiro_translation.lua", "TRANSLATION"), ("majiro_text_resources.lua", "RESOURCES")):
        lua.globals()[global_name] = module(lua, "runtime/" + name)
    checks = lua.execute(r'''
      local checks=0
      local calls=0
      local options={cp932=function(char)calls=calls+1;return char=='A'and'A'or'xx'end}
      local width=TEXT.width_cache(options)
      for _=1,20 do assert(width('A')==1 and width('汉')==2)end
      assert(calls==2,'character widths were not memoized');checks=checks+1
      local replaced=0
      options.cp932=function(char)replaced=replaced+1;return char=='A'and'A'or'zz'end
      assert(width('A')==1 and replaced==1,'encoder replacement retained stale widths');checks=checks+1
      options.text_width_cache=false
      width('A');width('A');assert(replaced==3,'width cache fallback did not restore encoding calls');checks=checks+1
      local display_calls=0
      local encoded=TRANSLATION.display_bytes('A汉A汉',function(char)
        display_calls=display_calls+1;return char=='A'and'A'or'xx'
      end)
      assert(#encoded==6 and display_calls==2,'display byte cache changed output or repeated encoding');checks=checks+1

      local requests,providers,state={},{},{}
      local options={text_width=TEXT.width_cache({}),graphics=function(request)
        requests[#requests+1]=request;return'OK'
      end}
      local c,actions=CONSOLE.install(function(name,fn)providers[name]=fn end,state,options,function()end)
      c.configuration={1,0,0,200,200};c.font_spec={'',20,10,38};c.x,c.y=0,0;c.page={};c.voice_rects={}
      local entry={text='AB',name='',font_spec={'',20,10,38},configuration={1,0,0,200,200},
        page={{text='A',x=0,y=0},{text='B',x=10,y=0}},x=20,y=0}
      actions.redraw({}, {entry=entry})
      assert(#requests==2 and requests[1]:match('^glyphs 1 0 0 ')and
        requests[2]:match('^glyphs 1 10 0 '),'stored history positions were not reused');checks=checks+1
      requests={};c.configuration={1,0,0,5,200};c.x,c.y=0,0;c.page={}
      actions.redraw({}, {entry=entry})
      assert(#requests==2 and requests[2]:match('^glyphs 1 0 38 '),'changed history area did not reflow');checks=checks+1
      requests={};c.configuration={1,0,0,200,200};c.x,c.y=0,0;c.page={};options.history_layout_cache=false
      actions.redraw({}, {entry=entry})
      assert(#requests==1,'history layout fallback did not reparse');checks=checks+1

      local function preflight(enabled)
        local names={'start.mjo'};for i=1,9 do names[#names+1]='s'..i..'.mjo'end
        local metadata='return {scripts={'
        for _,name in ipairs(names)do
          metadata=metadata..string.format('[%q]={sha256=%q,code_size=1000},',name,string.rep('a',64))
        end
        metadata=metadata..'}}'
        local created,applications,api={},0
        local host={game_text=function()return metadata end,
          storage=function()return'OK '..string.rep('b',64)end,
          text_resource_names=function()return names end,
          patch_resource_names=function()
            local rows={};for _,name in ipairs(names)do rows[#rows+1]='patch\t'..name end;return rows
          end,
          script=function(name)
            api.verify(name,string.rep('a',64),'source_mjo',name)
            local script={name=name,source_sha256=string.rep('a',64),code_size=1000}
            created[name]=script;return script
          end,
          seal_text_resources=function()end}
        local config={text_adapter={kind='sequential_text_v1',path='adapter'},
          script_layers={{directory='patch',kind='source_mjo'}}}
        api=RESOURCES.new('local',config,host,function(path)
          assert(path=='runtime/majiro_text_patch.lua')
          return {new=function()return{apply=function(script)
            applications=applications+1;script.text_patch='fixture';return script
          end}end}
        end)
        api.preflight_cache=enabled;api.preflight()
        local expected={};for name,script in pairs(created)do expected[name]=script end
        local hits,misses=0,0
        for _,name in ipairs(names)do
          local result=api.apply(host.script(name))
          if result==expected[name]then hits=hits+1 else misses=misses+1 end
        end
        return hits,misses,applications
      end
      local hits,misses,applications=preflight(true)
      assert(hits==8 and misses==2 and applications==12,'bounded preflight products were not reused');checks=checks+1
      hits,misses,applications=preflight(false)
      assert(hits==0 and misses==10 and applications==20,'preflight cache fallback did not reapply patches');checks=checks+1
      return checks
    ''')

    system, _ = make_system(lua)
    lua.globals()["SYSTEM"] = system
    lua.execute(r'''
      local vm={}
      SYSTEM.state.persist_dirty=false
      SYSTEM.providers['$reg_write'](vm,{'A',1});assert(SYSTEM.state.persist_dirty)
      SYSTEM.state.persist_dirty=false;SYSTEM.providers['$reg_write'](vm,{'a',1})
      assert(not SYSTEM.state.persist_dirty,'identical registry write dirtied the profile')
      SYSTEM.providers['$reg_write'](vm,{'A',2});assert(SYSTEM.state.persist_dirty)
      SYSTEM.state.persist_dirty=false;SYSTEM.providers['$reg_write_string'](vm,{'TITLE','same'})
      SYSTEM.state.persist_dirty=false;SYSTEM.providers['$reg_write_string'](vm,{'title','same'})
      assert(not SYSTEM.state.persist_dirty,'identical registry string dirtied the profile')
    ''')
    fallback, _ = make_system(lua, registry_write_dedup=False)
    lua.globals()["FALLBACK"] = fallback
    lua.execute(r'''
      FALLBACK.state.persist_dirty=false
      FALLBACK.providers['$reg_write']({}, {'A',1});FALLBACK.state.persist_dirty=false
      FALLBACK.providers['$reg_write']({}, {'a',1})
      assert(FALLBACK.state.persist_dirty,'registry dedup fallback changed the old dirty request')
    ''')
    checks += 2

    lazy, loads = make_system(lua, lazy_tile_tables=True)
    assert "scripts/tile_ai.lua" not in loads and "runtime/majiro_tile_program.lua" not in loads
    lazy["state"]["tiles_actions"]["get"](0x4A0000)
    lazy["state"]["tiles_actions"]["get"](0x4A0000)
    assert loads.get("scripts/tile_ai.lua") == 1 and "runtime/majiro_tile_program.lua" not in loads
    lua.globals()["LAZY"] = lazy
    lua.execute("assert(not pcall(LAZY.providers[0xd583668c],{globals={}},{}))")
    assert loads.get("runtime/majiro_tile_program.lua") == 1
    direct, direct_loads = make_system(lua, lazy_tile_tables=True)
    direct["state"]["tiles_actions"]["run_ai"]()
    assert direct_loads.get("scripts/tile_ai.lua") == 1 and direct_loads.get("runtime/majiro_tile_machine.lua") == 1
    _, eager_loads = make_system(lua, lazy_tile_tables=False)
    assert eager_loads.get("scripts/tile_ai.lua") == 1 and eager_loads.get("runtime/majiro_tile_program.lua") == 1
    checks += 3

    store_report = store_checks(lua)
    profile_report = profile_checks(lua)
    incremental = incremental_profile_checks(lua)
    assert profile_report["unchanged_hashes"] == 0
    assert profile_report["retry_hashes"] == 0
    assert profile_report["readmark_commit_hashes"] == 2
    assert profile_report["readmark_commit_writes"] == 3
    return {"checks": checks + store_report.pop("checks") + 3, "store": store_report,
            "profile": profile_report, "incremental_profile": incremental}


def incremental_profile_checks(lua):
    codec = module(lua, 'runtime/majiro_codec.lua')
    progress = module(lua, 'runtime/majiro_progress.lua')
    stores = module(lua, 'runtime/majiro_store.lua')
    files, calls = {}, {}
    fail = False
    def host(request):
        operation = request.split(' ', 1)[0].split('\n', 1)[0]
        calls[operation] = calls.get(operation, 0) + 1
        if request.startswith('sha256\n'):
            return 'OK ' + hashlib.sha256(request[7:].encode()).hexdigest()
        head, _, data = request.partition('\n')
        op, name = head.split(' ', 1)
        if op == 'save_exists': return 'OK ' + str(int(name in files))
        if op == 'save_read': return 'OK data\n' + files[name] if name in files else 'OK absent'
        if op == 'save_write':
            if fail and name.endswith('.mjs'): return 'ERR injected atomic publication failure'
            files[name] = data
            return 'OK'
        if op == 'save_delete': files.pop(name, None); return 'OK'
        raise AssertionError(op)
    policy = lua.table_from({'progress_codec': progress, 'partition_foreign': True})
    make_store = lambda: stores['new'](codec, host, 'a' * 64, None, policy)
    result = []
    for count in (1136, 13181, 100000):
        files.clear()
        store = make_store()
        profile = lua.eval('''function(count)
          local lines={};for i=1,count do lines['native-source:'..i]=true end
          return {progress={read={},lines=lines,pictures={},scripts={}},settings={volume=700},
            registry={sample=1},persistent_globals={[1]=string.rep('unchanged',25000)},preference_tokens={}}
        end''')(count)
        # Begin with an actual old, inline-profile index, then cold-load it.
        old = stores['new'](codec, host, 'a' * 64)
        old['commit'](old, lua.table_from({'schema': 1, 'identity': 'a' * 64,
                                        'slots': lua.table(), 'profile': profile}))
        store = make_store()
        live = store['load_index'](store)['profile']
        store['commit_profile'](store, live, lua.table_from({'all': True}))
        state = lua.table_from({'progress': live['progress']})
        tracker = progress['track'](state)
        tracker['reset']()
        lua.globals().PACKED_MARKS = 0
        lua.globals().P = progress
        lua.execute('''ORIGINAL_PACK=P.pack;P.pack=function(value)
          for _,field in ipairs{'read','lines'}do
            for _ in pairs(value[field]or{})do PACKED_MARKS=PACKED_MARKS+1 end
          end
          return ORIGINAL_PACK(value)
        end''')
        timings, work = [], []
        for i in range(1, 9):
            state['progress_changed']('lines', 'native-source:' + str(count + i), True)
            calls.clear();lua.globals().PACKED_MARKS = 0
            started = time.perf_counter()
            store['commit_profile'](store, live, tracker['pending']())
            timings.append((time.perf_counter() - started) * 1000)
            work.append(lua.globals().PACKED_MARKS)
            assert work[-1] <= 2048, 'unrelated readmarks were traversed'
            assert calls.get('save_write', 0) == 3, calls
            assert calls.get('sha256', 0) == 2, calls
            tracker['reset']()
        calls.clear()
        assert not state['progress_changed']('lines', 'native-source:' + str(count + 8), True)
        store['commit_profile'](store, live, tracker['pending']())
        assert not calls, 'clean progress touched storage or hashing'
        # Failed index publication must leave even the in-memory profile old.
        key = 'another-source:900000'
        state['progress_changed']('lines', key, True)
        previous = files['index.mjs']
        fail = True
        ok = lua.eval('function(s,p,c)return(pcall(s.commit_profile,s,p,c))end')(
            store, live, tracker['pending']())
        assert not ok and files['index.mjs'] == previous
        assert store['load_index'](store)['profile']['progress']['lines'][key] is None
        fail = False
        store['commit_profile'](store, live, tracker['pending']());tracker['reset']()
        assert make_store()['load_index'](make_store())['profile']['progress']['lines'][key] is True
        # Retiring marks also removes an empty shard descriptor.
        state['progress_changed']('lines', 'legacy.mjo:90123', True)
        store['commit_profile'](store, live, tracker['pending']());tracker['reset']()
        state['progress_changed']('lines', 'legacy.mjo:90123', None)
        store['commit_profile'](store, live, tracker['pending']());tracker['reset']()
        cold = make_store();loaded = cold['load_index'](cold)
        assert loaded['profile']['progress']['lines']['legacy.mjo:90123'] is None
        assert loaded['profile_objects']['progress/lines/legacy.mjo:44'] is None
        assert loaded['profile']['persistent_globals'][1] == 'unchanged' * 25000
        progress['pack'] = lua.globals().ORIGINAL_PACK
        result.append({'existing_marks': count, 'median_update_ms': statistics.median(timings),
                       'max_marks_examined': max(work), 'writes_per_update': 3,
                       'hashes_per_update': 2, 'clean_host_calls': 0,
                       'old_inline_migrated': True, 'failed_index_preserved': True,
                       'empty_legacy_shard_removed': True})
    return result


def store_checks(lua):
    codec = module(lua, "runtime/majiro_codec.lua")
    stores = module(lua, "runtime/majiro_store.lua")
    files = {}
    counts = {}
    index_writes = [0]
    failure = [False]

    def count(action):
        counts[action] = counts.get(action, 0) + 1

    def host(request):
        if request.startswith("sha256\n"):
            return "OK " + hashlib.sha256(request[7:].encode("utf8")).hexdigest()
        operation, _, rest = request.partition(" ")
        name, _, data = rest.partition("\n")
        count(operation)
        if operation == "save_exists":
            return "OK " + str(int(name in files))
        if operation == "save_read":
            return "OK data\n" + files[name] if name in files else "OK absent"
        if operation == "save_write":
            if failure[0] and name.endswith(".mjs"):
                return "ERR injected index failure"
            files[name] = data
            if name.endswith(".mjs"):
                index_writes[0] += 1
            return "OK"
        if operation == "save_delete":
            files.pop(name, None)
            return "OK"
        raise AssertionError(operation)

    store = stores["new"](codec, host, "a" * 64)
    data = "shared-save-payload-" * 100
    first = store["put"](store, data)
    after_first = dict(counts)
    second = store["put"](store, data)
    assert list(first["parts"]) == list(second["parts"])
    assert counts.get("save_read", 0) == after_first.get("save_read", 0)
    assert counts["save_exists"] == after_first["save_exists"] + 1
    assert store["get"](store, first) == data
    key = first["parts"][1] + ".mjb"
    del files[key]
    store["put"](store, data)
    assert key in files and store["get"](store, first) == data

    lua.globals()["codec"] = codec
    lua.globals()["store"] = store
    index = lua.eval("function(object)return{schema=1,identity=store.identity,slots={one={snapshot=object,graphics={}}}}end")(first)
    store["commit"](store, index)
    published = index_writes[0]
    store["commit"](store, codec["clone"](index))
    assert index_writes[0] == published, "unchanged index was republished"
    store["commit"](store, store["load_index"](store))
    assert index_writes[0] == published, "loaded unchanged index was republished"
    failure[0] = True
    index["slots"]["one"] = None
    assert not lua.eval("function(store,index)return (pcall(store.commit,store,index))end")(store, index)
    failure[0] = False
    assert store["load_index"](store)["slots"]["one"] is not None, "failed atomic index replacement changed live index"
    cold = stores["new"](codec, host, "a" * 64)
    restored = cold["load_index"](cold)
    assert cold["get"](cold, restored["slots"]["one"]["snapshot"]) == data
    files[first["parts"][1] + ".mjb"] = "corrupt"
    assert not lua.eval("function(store,object)return (pcall(store.get,store,object))end")(cold, first)
    files[first["parts"][1] + ".mjb"] = data

    legacy = stores["new"](codec, host, "a" * 64, None, lua.table_from({"index_dedup": False}))
    legacy["commit"](legacy, legacy["load_index"](legacy))
    assert index_writes[0] == published + 1, "index dedup fallback did not republish"
    return {"checks": 7, "verified_chunk_reads_avoided": True, "evicted_chunk_rewritten": True,
            "unchanged_index_writes": 0, "interrupted_index_preserved": True,
            "cold_old_index_read": True, "corruption_still_rejected": True, "fallback_index_writes": 1}


def profile_checks(lua, source=None, progress_source=None):
    codec = module(lua, "runtime/majiro_codec.lua")
    progress = lua.execute(progress_source) if progress_source else module(lua, "runtime/majiro_progress.lua")
    stores = lua.execute(source) if source else module(lua, "runtime/majiro_store.lua")
    files = {}
    hashes = writes = 0
    fail = False

    def host(request):
        nonlocal hashes, writes
        if request.startswith("sha256\n"):
            hashes += 1
            return "OK " + hashlib.sha256(request[7:].encode("utf8")).hexdigest()
        operation, _, rest = request.partition(" ")
        name, _, data = rest.partition("\n")
        if operation == "save_exists":
            return "OK " + str(int(name in files))
        if operation == "save_read":
            return "OK data\n" + files[name] if name in files else "OK absent"
        if operation == "save_write":
            if fail and name == "index.mjs":
                return "ERR injected index failure"
            writes += 1
            files[name] = data
            return "OK"
        raise AssertionError(operation)

    policy = lua.table_from({"progress_codec": progress, "partition_foreign": True})
    make_store = lambda: stores["new"](codec, host, "a" * 64, None, policy)
    store = make_store()
    index = lua.execute(r'''
      local read={}
      for i=1,10000 do read['story.mjo:'..i]=true end
      return {schema=1,identity=string.rep('a',64),slots={},profile={
        settings={save=true},registry={sample=1},progress={read=read,lines={}},
        persistent_globals={[1]=string.rep('data',50000)},preference_tokens={}}}
    ''')
    store["commit"](store, index)
    store = make_store()
    index = store["load_index"](store)
    hashes = writes = 0
    store["commit"](store, index)
    unchanged = hashes
    assert writes == 0, "unchanged cold profile was republished"
    index["profile"]["progress"]["read"]["story.mjo:10001"] = True
    old_index = files["index.mjs"]
    fail = True
    commit_ok = lua.eval("function(store,index)return (pcall(store.commit,store,index))end")
    assert not commit_ok(store, index)
    assert files["index.mjs"] == old_index
    assert store["load_index"](store)["profile"]["progress"]["read"]["story.mjo:10001"] is None
    fail = False
    hashes = writes = 0
    store["commit"](store, index)
    retry_hashes = hashes
    # The new objects were already written by the interrupted attempt.
    assert writes == 1 and files["index.mjs"] != old_index
    index["profile"]["progress"]["read"]["story.mjo:10002"] = True
    hashes = writes = 0
    started = time.perf_counter()
    store["commit"](store, index)
    elapsed = (time.perf_counter() - started) * 1000
    commit_hashes = hashes
    commit_writes = writes
    cold = make_store()
    profile = cold["load_index"](cold)["profile"]
    assert profile["progress"]["read"]["story.mjo:10001"] is True
    assert profile["progress"]["read"]["story.mjo:10002"] is True
    assert profile["persistent_globals"][1] == "data" * 50000
    return {"unchanged_hashes": unchanged, "retry_hashes": retry_hashes, "readmark_commit_hashes": commit_hashes,
            "readmark_commit_writes": commit_writes, "readmark_commit_ms": elapsed,
            "failed_publication_preserved": True}


def boot_checks(flavor, wait=None, cache=True):
    runtime = importlib.import_module("lupa." + flavor).LuaRuntime
    lua = runtime(unpack_returned_tuples=True)
    stubs = dict(BOOT_STUBS)
    environment = "{}" if wait is None else "{MAJIRO_TRANSLATION_WAIT_MS='" + str(wait) + "'}"
    stubs["runtime/player_configuration.lua"] = (
        "return {make=function()return {identity=string.rep('c',64),width=1280,height=720,environment=" + environment + "}end}")
    stubs["runtime/majiro_translation.lua"] = """return {display_bytes=function(text)return text end,
      new=function(options)BOOT_TRANSLATION=options;return{before_instruction=function()return false end,
        poll=function()end}end}"""
    calls = [0]

    def asset(name):
        calls[0] += 1
        if name in stubs:
            return stubs[name]
        if name.startswith("scripts/"):
            return (ROOT / "player/tables" / Path(name).name).read_text(encoding="utf8")
        return player_path(name).read_text(encoding="utf8")

    lua.globals()["REAL_VM"] = module(lua, "runtime/majiro_vm.lua")
    lua.globals()["ASSET"] = asset
    lua.execute("""HOST={asset_text=ASSET,set_text_identity=function()end,
      text_mode=function()return'online'end,translation=function()return''end,
      script=function(name)return{name=name,main=0,functions={},code={{0,0x82c,0}}}end}""")
    previous = os.environ.get("MAJIRO_MODULE_CACHE")
    os.environ["MAJIRO_MODULE_CACHE"] = "1" if cache else "0"
    try:
        lua.execute((ROOT / "player/runtime/player_boot.lua").read_text(encoding="utf8"))
    finally:
        if previous is None:
            os.environ.pop("MAJIRO_MODULE_CACHE", None)
        else:
            os.environ["MAJIRO_MODULE_CACHE"] = previous
    result = lua.execute(r'''
      local first=BOOT_OPTIONS.modules('runtime/majiro_vm.lua')
      local second=BOOT_OPTIONS.modules('runtime/majiro_vm.lua')
      return BOOT_TRANSLATION.wait_ms,first==second
    ''')
    expected = 15000 if wait == "legacy" else int(wait) if wait is not None else 1500
    assert result[0] == expected
    assert result[1] is cache
    repeated = lua.execute("return BOOT_OPTIONS.modules('runtime/majiro_vm.lua')==BOOT_OPTIONS.modules('runtime/majiro_vm.lua')")
    assert repeated is cache
    return {"wait_ms": result[0], "module_result_reused": result[1]}


def persistence_schedule_checks(flavor):
    lua = importlib.import_module('lupa.' + flavor).LuaRuntime(unpack_returned_tuples=True)
    stubs = dict(BOOT_STUBS)
    stubs['runtime/majiro_syscalls.lua'] = stubs['runtime/majiro_syscalls.lua'].replace(
        'return {state=', 'BOOT_SYSTEM={state=').replace(
        'flush=function()end', 'flush=function()if BOOT_SYSTEM.state.persist_dirty then FLUSHES=FLUSHES+1;BOOT_SYSTEM.state.persist_dirty=false end end').replace(
        'maintenance_step=function()end}}end}',
        'maintenance_step=function()MIGRATIONS=MIGRATIONS+1 end}};return BOOT_SYSTEM end}')
    stubs['runtime/majiro_store_gc.lua'] = '''return {new=function()return {
      step=function()GC_STEPS=GC_STEPS+1 end,close=function()end}end}'''
    def asset(name):
        if name in stubs: return stubs[name]
        if name.startswith('scripts/'): return (ROOT / 'player/tables' / Path(name).name).read_text('utf8')
        return player_path(name).read_text('utf8')
    lua.globals().ASSET = asset
    lua.globals().REAL_VM = module(lua, 'runtime/majiro_vm.lua')
    lua.execute('''FLUSHES=0;GC_STEPS=0;MIGRATIONS=0
      HOST={asset_text=ASSET,set_text_identity=function()end,
        script=function(name)return{name=name,main=0,functions={},code={{0,0x82c,0}}}end}''')
    lua.execute((ROOT / 'player/runtime/player_boot.lua').read_text('utf8'))
    lua.execute('''
      -- Use the actual scheduler: its return value is 'waiting' while the
      -- VM lifetime status remains 'running' across a suspended source wait.
      BOOT_VM.waiting={kind='time',until_ms=200000}
      assert(BOOT_VM:run(10)=='waiting' and BOOT_VM.status=='running')
      BOOT_SYSTEM.state.persist_dirty=true
      for now=0,120000,1000 do PLAYER_TICK(now,{buttons=0,held_buttons=0})end
      assert(FLUSHES==0 and GC_STEPS==0,'typing caused persistence or maintenance')
      BOOT_SYSTEM.state.reading_wait=true
      BOOT_SYSTEM.state.present_requested=1
      PLAYER_TICK(120000,{buttons=0,held_buttons=0})
      assert(FLUSHES==0 and GC_STEPS==0,'ran maintenance before present receipt')
      BOOT_SYSTEM.state.present_completed=1
      BOOT_VM.external_checker={}
      PLAYER_TICK(120000,{buttons=0,held_buttons=0})
      assert(FLUSHES==0 and GC_STEPS==0,'ran maintenance during an external request')
      BOOT_VM.external_checker=nil
      BOOT_SYSTEM.state.invalidate=false
      PLAYER_TICK(120000,{buttons=0,held_buttons=0})
      assert(FLUSHES==0 and GC_STEPS==0,'ran maintenance inside a drawing transaction')
      BOOT_SYSTEM.state.invalidate=true
      PLAYER_TICK(120001,{buttons=0,held_buttons=0})
      assert(FLUSHES==1 and GC_STEPS==1 and MIGRATIONS==1)
      BOOT_SYSTEM.state.persist_dirty=true
      for now=120002,149999,1000 do PLAYER_TICK(now,{buttons=0,held_buttons=0})end
      assert(FLUSHES==1,'reintroduced a two-second save')
      PLAYER_TICK(150002,{buttons=0,held_buttons=0});assert(FLUSHES==2)
      local flush=BOOT_SYSTEM.saves.flush
      local attempts=0
      BOOT_SYSTEM.saves.flush=function()attempts=attempts+1;error('injected write failure')end
      BOOT_SYSTEM.state.persist_dirty=true
      PLAYER_TICK(180003,{buttons=0,held_buttons=0})
      assert(BOOT_SYSTEM.state.persist_dirty and attempts==1)
      PLAYER_TICK(180004,{buttons=0,held_buttons=0})
      assert(attempts==1,'failed storage retried on every tick')
      BOOT_SYSTEM.saves.flush=flush
      PLAYER_TICK(210004,{buttons=0,held_buttons=0})
      assert(FLUSHES==3 and not BOOT_SYSTEM.state.persist_dirty)
      BOOT_SYSTEM.state.persist_dirty=true;PLAYER_SUSPEND();assert(FLUSHES==4)
      PLAYER_SUSPEND();assert(FLUSHES==4,'clean suspend republished profile')
      BOOT_SYSTEM.state.media={channels={}};HOST.movie=function()end
      PLAYER_SHUTDOWN();assert(FLUSHES==4,'clean shutdown republished profile')
    ''')
    lua.execute('''
      assert(PLAYER_TICK_PHASES()==nil,'phase allocations enabled outside capture')
      PLAYER_PHASE_TIMING(true);PLAYER_TICK(150003,{buttons=0,held_buttons=0})
      local phases=PLAYER_TICK_PHASES()
      assert(type(phases)=='table'and phases.poll_us and phases.vm_us and phases.profile_us)
      for _,value in pairs(phases)do assert(value>=0)end
      PLAYER_PHASE_TIMING(false);assert(PLAYER_TICK_PHASES()==nil)
    ''')
    lua.execute('''HOST.monotonic_seconds=function()return MONOTONIC end
      MONOTONIC=500;FLUSHES=0''')
    lua.execute((ROOT / 'player/runtime/player_boot.lua').read_text('utf8'))
    lua.execute('''
      BOOT_VM.waiting={kind='time',until_ms=20000000}
      BOOT_SYSTEM.state.ui_waiting=true;BOOT_SYSTEM.state.persist_dirty=true
      PLAYER_TICK(9000000,{})
      MONOTONIC=529;PLAYER_TICK(18000000,{})
      assert(FLUSHES==0,'loading a future game clock forced an early commit')
      MONOTONIC=530;PLAYER_TICK(25,{})
      assert(FLUSHES==1,'loading an older game clock suppressed the scheduled commit')
    ''')
    return {'real_scheduler_wait': True, 'failed_write_retried': True, 'clock_restore_safe': True,
            'typing_flushes': 0, 'minimum_idle_flush_interval_ms': 30000,
            'dirty_suspend_flushes': 1, 'clean_suspend_and_shutdown_flushes': 0}


def bench_lua(flavor):
    lua = importlib.import_module("lupa." + flavor).LuaRuntime(unpack_returned_tuples=True)
    lua.globals()["TEXT"] = module(lua, "runtime/majiro_text.lua")
    lua.globals()["VM"] = module(lua, "runtime/majiro_vm.lua")
    lua.globals()["OPS"] = module(lua, "resources/scripts/opcodes.lua")
    lua.execute(r'''
      function MEASURE_WIDTH(enabled,count)
        local calls=0;local options={text_width_cache=enabled,cp932=function(char)
          calls=calls+1;local work=0;for i=1,16 do work=work+i end;return'xx'
        end}
        local width=TEXT.width_cache(options);local sum=0
        for i=1,count do sum=sum+width('汉')end
        return sum,calls
      end
      function MEASURE_SYSCALLS(capture,count)
        local script={name='bench.mjo',main=0,functions={},code={{0,0x800,1},{6,0x834,1234,1},
          {14,0x82f},{16,0x82c,0}}}
        local vm=VM.new{opcodes=OPS,loader=function()return script end,capture_syscall=capture,
          stats_enabled=false,trace_limit=0,syscall=function()return 0 end}
        vm:begin(script.name);vm:run(count)
        return vm.steps,vm.syscall_count,vm.last_syscall~=nil
      end
    ''')
    timings = {"width": {"before": [], "after": []}, "syscall": {"before": [], "after": []}}
    for repeat in range(5):
        for variant, enabled in (("before", False), ("after", True)) if repeat % 2 == 0 else (("after", True), ("before", False)):
            began = time.perf_counter()
            value = lua.globals()["MEASURE_WIDTH"](enabled, 200000)
            assert value[0] == 400000 and value[1] == (1 if enabled else 200000)
            timings["width"][variant].append((time.perf_counter() - began) * 1000)
            began = time.perf_counter()
            capture = not enabled
            value = lua.globals()["MEASURE_SYSCALLS"](capture, 200000)
            assert value[0] == 200000 and value[2] is capture
            timings["syscall"][variant].append((time.perf_counter() - began) * 1000)
    startup = {"before": [], "after": []}
    for repeat in range(3):
        for variant, lazy in (("before", False), ("after", True)) if repeat % 2 == 0 else (("after", True), ("before", False)):
            lua.eval("collectgarbage")("collect")
            began = time.perf_counter()
            make_system(lua, lazy_tile_tables=lazy)
            startup[variant].append((time.perf_counter() - began) * 1000)
    def summarize(values):
        return {"before_ms": statistics.median(values["before"]), "after_ms": statistics.median(values["after"]),
                "speedup": statistics.median(values["before"]) / statistics.median(values["after"]),
                "samples_ms": values}
    return {"width_200k": summarize(timings["width"]), "syscalls_200k": summarize(timings["syscall"]),
            "system_install": summarize(startup), "device_accessed": False,
            "scope": "same current source; before uses each feature's fallback switch"}


NATIVE_PROBE = r'''
#include "lua_script.hpp"
#include "majiro_native_import.hpp"
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
int fixture(lua_State* state) {
  try {
    size_t size=0;const char* raw=luaL_checklstring(state,1,&size);
    const char* name=luaL_optstring(state,2,"native-fixture.mjo");
    std::vector<uint8_t> bytes(raw,raw+size);
    majiro::push_script(state,name,bytes,majiro::native_import_sha256(bytes),[](const auto& text){
        return std::string(text.begin(),text.end());
    });
    return 1;
  }catch(const std::exception& error){return luaL_error(state,"native fixture: %s",error.what());}
}
int policy(lua_State* state) {
  _putenv(lua_toboolean(state,1)?"MAJIRO_SCRIPT_PARSE_CACHE=0":"MAJIRO_SCRIPT_PARSE_CACHE=");
  return 0;
}
int main(int argc,char** argv) {
    auto* state=luaL_newstate();luaL_openlibs(state);
    try {
        if(argc!=4)throw std::runtime_error("expected source root, Lua checks, current flag");
        lua_pushstring(state,argv[1]);lua_setglobal(state,"PROJECT_ROOT");
        lua_pushboolean(state,std::string(argv[3])=="1");lua_setglobal(state,"CURRENT_FEATURES");
        lua_pushcfunction(state,fixture);lua_setglobal(state,"PUSH_SCRIPT");
        lua_pushcfunction(state,policy);lua_setglobal(state,"SET_CACHE_POLICY");
        lua_pushcfunction(state,majiro::native_vm_run);lua_setglobal(state,"NATIVE_RUN");
        if(luaL_dofile(state,argv[2]))throw std::runtime_error(lua_tostring(state,-1));
        lua_close(state);return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';lua_close(state);return 1;}
}
'''


NATIVE_CHECKS = r'''
local VM=dofile(PROJECT_ROOT..'/player/runtime/majiro_vm.lua')
local OPS=dofile(PROJECT_ROOT..'/player/tables/opcodes.lua')
local CODEC=dofile(PROJECT_ROOT..'/player/runtime/majiro_codec.lua')
local function word(value)return string.char(value%256,math.floor(value/256)%256)end
local function dword(value)value=value%4294967296;return word(value%65536)..word(math.floor(value/65536))end
local function mjo(code,entry)
  return 'MajiroObjV1.000\0'..dword(0)..dword(0)..dword(1)..dword(7)..dword(entry or 0)..dword(#code)..code
end
local function ins(op,operand)return word(op)..(operand or'')end
local function integer(value)return ins(0x800,dword(value))end
local function load(hash)return ins(0x802,word(32)..dword(hash)..word(65535))end
local function store(hash)return ins(0x210,word(32)..dword(hash)..word(65535))end
local feature_checks=0
if CURRENT_FEATURES then
  local bytes=mjo(integer(1)..ins(0x82b))
  local first=PUSH_SCRIPT(bytes);assert(first.compact_parse_cached==0)
  local second=PUSH_SCRIPT(bytes);assert(second.compact_parse_cached==1)
  first:materialize();assert(type(second.code)=='userdata')
  local named=PUSH_SCRIPT(bytes,'other.mjo');assert(named.compact_parse_cached==0)
  assert(PUSH_SCRIPT(bytes,'other.mjo').compact_parse_cached==1)
  SET_CACHE_POLICY(true)
  assert(PUSH_SCRIPT(bytes,'disabled.mjo').compact_parse_cached==0)
  assert(PUSH_SCRIPT(bytes,'disabled.mjo').compact_parse_cached==0)
  SET_CACHE_POLICY(false)
  feature_checks=7
end
local function make(bytes,native)
  local script=PUSH_SCRIPT(bytes)
  local vm=VM.new{opcodes=OPS,loader=function()return script end,native_run=native and NATIVE_RUN or nil,
    stats_enabled=false,trace_limit=0,syscall=function()return 0 end}
  vm:begin(script.name);return vm
end
local function same(a,b)
  assert(CODEC.encode(a:export_state())==CODEC.encode(b:export_state()),'native state differs')
  assert(a.current_offset==b.current_offset,'current offset differs')
end
local line_code=ins(0x83a,word(7))..integer(2)..integer(3)..ins(0x118)..
  ins(0x83a,word(65535))..store(99)..integer(0)..ins(0x82b)
if CURRENT_FEATURES then
  local a,b=make(mjo(line_code),false),make(mjo(line_code),true)
  local la,lb={},{}
  a.line_changed=function(owner,frame)la[#la+1]={frame.line,owner.current_offset,owner.steps,#owner.stack}end
  b.line_changed=function(owner,frame)lb[#lb+1]={frame.line,owner.current_offset,owner.steps,#owner.stack}end
  a:run(100);b:run(100);same(a,b)
  assert(CODEC.encode(la)==CODEC.encode(lb),'native line callback state differs')
  assert(b.native_steps+1==b.steps and la[1][1]==7 and la[2][1]==-1,'line did not execute natively')
  local fallback=make(mjo(line_code),true);fallback.line_changed=b.line_changed;fallback.native_line=false
  local expected=make(mjo(line_code),false);expected.line_changed=b.line_changed
  expected:run(100);fallback:run(100);same(expected,fallback)
  assert(fallback.native_steps<fallback.steps,'native line fallback did not use Lua')
  feature_checks=feature_checks+4
end
local loop=integer(0)..store(17)..ins(0x83a,word(7))..load(17)..integer(1)..ins(0x118)..store(17)..ins(0x82c,dword(-38))
local bytes=mjo(loop)
local a,b=make(bytes,false),make(bytes,true)
for _,v in ipairs{a,b}do v.line_changed=function(owner,frame)owner.globals[1][91]=frame.line end end
for _=1,2 do a:run(30000);b:run(30000)end
same(a,b)
local first,last={},{}
for sample=1,7 do
  for _,native in ipairs(sample%2==1 and{false,true}or{true,false})do
    local v=native and b or a
    local began=os.clock();v:run(1000000);local elapsed=(os.clock()-began)*1000
    local values=native and last or first;values[#values+1]=elapsed
  end
end
same(a,b);table.sort(first);table.sort(last)
if CURRENT_FEATURES then assert(b.native_steps==b.steps,'line loop bypassed native execution')end
local parse_before,parse_after={0,0,0},{0,0,0}
if CURRENT_FEATURES then
  parse_before,parse_after={},{}
  local large=mjo(string.rep(integer(1),4000)..ins(0x82b))
  local keep
  for sample=1,5 do
    SET_CACHE_POLICY(true);collectgarbage('collect')
    local began=os.clock()
    for _=1,400 do PUSH_SCRIPT(large,'parse-bench.mjo')end
    parse_before[#parse_before+1]=(os.clock()-began)*1000
    SET_CACHE_POLICY(false)
    if not keep then keep=PUSH_SCRIPT(large,'parse-bench.mjo')end
    collectgarbage('collect');began=os.clock()
    for _=1,400 do PUSH_SCRIPT(large,'parse-bench.mjo')end
    parse_after[#parse_after+1]=(os.clock()-began)*1000
  end
  table.sort(parse_before);table.sort(parse_after);feature_checks=feature_checks+1
end
print(string.format('{"status":"passed","feature_checks":%d,"line_before_ms":%.6f,"line_after_ms":%.6f,"line_native_steps":%.0f,"line_steps":%.0f,"line_native_batches":%.0f,"parse_before_ms":%.6f,"parse_after_ms":%.6f,"parse_repetitions":400}',
  feature_checks,first[4],last[4],b.native_steps or 0,b.steps,b.native_batches or 0,
  parse_before[3],parse_after[3]))
'''


def command(folder, label, args, env, timeout=120, cwd=None):
    result = subprocess.run(list(map(str, args)), cwd=cwd or folder, env=env, capture_output=True, timeout=timeout)
    (folder / (label + ".log")).write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(label + " failed: " + str(folder / (label + ".log")))
    return result.stdout


def native_checks(folder):
    definitions = opcode_table()
    (folder / "majiro_opcodes.hpp").write_text(
        '#pragma once\n#include <array>\n#include <cstdint>\nnamespace majiro{\n'
        'struct Opcode{uint16_t code;const char* encoding;};\n'
        f'inline constexpr std::array<Opcode,{len(definitions)}> kOpcodes={{{{\n' +
        ',\n'.join(f'{{{code},"{encoding}"}}' for code, (_, encoding) in sorted(definitions.items())) +
        '\n}};}\n', encoding="ascii")
    (folder / "probe.cpp").write_text(NATIVE_PROBE, encoding="utf8")
    (folder / "checks.lua").write_text(NATIVE_CHECKS, encoding="utf8")
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    source = ROOT / "references/player/LuaJIT"
    lj = folder / "LuaJIT"
    shutil.copytree(source, lj, ignore=shutil.ignore_patterns(".git", "*.o", "*.obj", "*.a", "*.lib", "*.exe", "*.dll"))
    include = lj / "src"
    command(folder, "luajit_compile", ["cmd.exe", "/d", "/c", "msvcbuild.bat", "static"], env, cwd=include)
    report = {variant: {"feature_runs": [], "numeric_runs": []} for variant in ("baseline", "current")}
    try:
        for variant in ("baseline", "current"):
            work = folder / variant
            work.mkdir()
            if variant == "baseline":
                for name in ("lua_script.cpp", "native_vm.inc"):
                    raw = subprocess.run(["git", "show", "HEAD:player/core/" + name], cwd=ROOT,
                                         capture_output=True, check=True).stdout
                    (work / name).write_bytes(raw)
                script_source = work / "lua_script.cpp"
            else:
                script_source = ROOT / "player/core/lua_script.cpp"
            executable = work / "probe.exe"
            command(folder, variant + "_compile", [compiler, "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT",
                "/fp:strict", "/utf-8", "/I" + str(folder), "/I" + str(ROOT / "player/core"), "/I" + str(include),
                "/Fo" + str(work) + os.sep, "/Fe" + str(executable), folder / "probe.cpp", script_source,
                ROOT / "player/core/majiro_core.cpp", ROOT / "player/core/majiro_save.cpp",
                ROOT / "player/core/majiro_story_save.cpp", ROOT / "player/core/majiro_native_import.cpp",
                include / "lua51.lib"], env)
        for repeat in range(3):
            order = ("baseline", "current") if repeat % 2 == 0 else ("current", "baseline")
            for variant in order:
                executable = folder / variant / "probe.exe"
                feature = command(folder, f"{variant}_feature_{repeat}", [executable, ROOT, folder / "checks.lua",
                    "1" if variant == "current" else "0"], env)
                numeric = command(folder, f"{variant}_numeric_{repeat}", [executable, ROOT,
                    ROOT / "scripts/tests/native_vm_checks.lua", "0"], env)
                report[variant]["feature_runs"].append(json.loads(feature))
                report[variant]["numeric_runs"].append(json.loads(numeric))
        for variant in ("baseline", "current"):
            for kind, fields in (("feature", ("line_before_ms", "line_after_ms", "parse_before_ms", "parse_after_ms")),
                                 ("numeric", ("before_ms", "after_ms"))):
                rows = report[variant][kind + "_runs"]
                summary = dict(rows[0])
                for field in fields:
                    summary[field] = statistics.median(row[field] for row in rows)
                summary["process_samples"] = [{field: row[field] for field in fields} for row in rows]
                report[variant][kind] = summary
    finally:
        shutil.rmtree(lj, ignore_errors=True)
        for variant in ("baseline", "current"):
            work = folder / variant
            for path in work.glob("*.obj"):
                path.unlink(missing_ok=True)
            (work / "probe.exe").unlink(missing_ok=True)
    return report


def main():
    folder = archive_dir("lua_vm_save_scheduling_20261210")
    report = {"status": "running", "timestamp": timestamp(), "device_accessed": False,
              "scope": "production Lua, content-addressed save store and pinned LuaJIT native probes; no Android device",
              "evidence": str(folder.relative_to(ROOT)), "runtimes": {}}
    source_paths = ("player/runtime/player_boot.lua", "player/runtime/majiro_vm.lua",
        "player/runtime/majiro_store.lua", "player/runtime/majiro_progress.lua", "player/runtime/majiro_console.lua",
        "player/runtime/majiro_text_resources.lua", "player/core/lua_script.cpp", "player/core/native_vm.inc",
        "scripts/tests/test_lua_vm_save_scheduling_20261210.py")
    initial_hashes = {name: sha256(ROOT / name) for name in source_paths}
    try:
        for flavor in ("lua51", "luajit21"):
            report["runtimes"][flavor] = lua_checks(flavor)
        report["boot"] = {"default": boot_checks("luajit21"),
                          "configured": boot_checks("luajit21", 250),
                          "legacy": boot_checks("lua51", "legacy"),
                          "module_fallback": boot_checks("lua51", cache=False)}
        report['persistence_schedule'] = {kind: persistence_schedule_checks(kind)
                                          for kind in ('lua51', 'luajit21')}
        report["benchmark"] = bench_lua("luajit21")
        report["native"] = native_checks(folder)
        report["status"] = "passed"
    finally:
        report["source_sha256"] = {name: sha256(ROOT / name) for name in source_paths}
        report["source_changed_during_test"] = report["source_sha256"] != initial_hashes
        if report["status"] == "passed" and report["source_changed_during_test"]:
            report["status"] = "failed"
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/lua_vm_save_scheduling_20261210.json", report)
    if report["status"] != "passed":
        raise RuntimeError("source changed during verification")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
