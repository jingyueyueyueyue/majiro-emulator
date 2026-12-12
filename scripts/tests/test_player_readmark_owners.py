"""Compare original line bitmap ownership with main/child/independent VM threads."""
from pathlib import Path
import struct
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / "convert")]
from port_common import ROOT, archive_dir, read_json, timestamp, write_json
from original_opcode import OpcodeOracle
from audit_player_semantics import registered_providers


def main():
    samples = read_json(ROOT / "reports/opcode_dispatch.json")["samples"]
    rows = []
    for sample in samples:
        oracle = OpcodeOracle(sample)
        for owner in (0, 1, 2):
            for already_read in (False, True):
                record, bitmap = oracle.DATA + 0x40000, oracle.DATA + 0x41000
                oracle.machine.mem_write(record, bytes(0x100))
                oracle.write_u32(record + 0x88, bitmap)
                oracle.machine.mem_write(bitmap, bytes([8 if already_read else 0]) + bytes(31))
                oracle.execute("line", [], struct.pack("<H", 3), budget=30000,
                               context_fields={4: owner},
                               frame_fields={oracle.frame_stride - 12: record})
                original = bytes(oracle.machine.mem_read(bitmap, 1))[0] != 0
                lua, _, _, system = registered_providers()
                module = lua.execute((ROOT / "player/runtime/majiro_vm.lua").read_text("utf8"))
                ops = lua.execute((ROOT / "player/tables/opcodes.lua").read_text("utf8"))
                actual, current, native_text, offset_marks = lua.eval("""function(mod,ops,system,owner,read)
                  local script={name='marks.mjo',source_sha256='marks',main=0,line_count=8,
                    functions={{99,0}},code={{0,0x83a,3},{4,0x191},{6,0x82c,4}}}
                  local vm=mod.new{opcodes=ops,loader=function()return script end,
                    syscall=system.invoke,line_changed=system.line_changed}
                  vm:begin(script.name)
                  if owner~=0 then vm:select_thread(vm:spawn(99,{},owner==2))end
                  system.state.current_line_read=true
                  if read then system.state.progress.lines['marks:3']=true end
                  vm:step()
                  system.text.execute(vm,'text','readmark fixture')
                  local count=0;for _ in pairs(system.state.reading_positions)do count=count+1 end
                  return system.state.progress.lines['marks:3']==true,system.state.current_line_read,
                    system.state.current_text_read,count
                end""")(module, ops, system, owner, already_read)
                assert actual == original, (sample["sample"], owner, already_read, actual, original)
                assert current == (already_read if owner == 0 else True)
                if owner == 0:
                    assert native_text == already_read and offset_marks == 0
                rows.append({"sample": sample["sample"], "native_owner": owner,
                             "already_read": already_read, "marked_after": original})
        print(sample["sample"], "six original readmark owner cases passed", flush=True)
    migration = migration_checks()
    folder = archive_dir("player_readmark_owners")
    report = {"timestamp": timestamp(), "status": "passed", "comparisons": len(rows), "cases": rows,
              "scope": "original native bitmap writes; production VM main/independent/child line callbacks",
              "device_accessed": False, "legacy_offset_migration": migration}
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/player_readmark_owners.json", report)


def migration_checks():
    from importlib import import_module
    from test_lua_vm_save_scheduling_20261210 import make_system, module
    from test_save_maintenance import Fixture
    cases = []
    for kind in ('lua51', 'luajit21'):
        lua = import_module('lupa.' + kind).LuaRuntime(unpack_returned_tuples=True)
        progress = lua.eval('''{read={['marks.mjo:4']=true,['marks.mjo:99']=true},
          lines={['exact-source:3']=true},pictures={}}''')
        system, _ = make_system(lua, progress=progress)
        lua.globals().SYSTEM = system
        lua.globals().VM = module(lua, 'runtime/majiro_vm.lua')
        lua.globals().OPS = module(lua, 'resources/scripts/opcodes.lua')
        lua.execute('''
          local script={name='marks.mjo',source_sha256='exact-source',line_count=8,main=0,
            functions={},code={{0,0x83a,3},{4,0x840,'fixture'},{20,0x82c,0}}}
          local vm=VM.new{opcodes=OPS,loader=function()return script end,
            syscall=SYSTEM.invoke,line_changed=SYSTEM.line_changed,script_loaded=SYSTEM.script_loaded}
          vm:begin(script.name)
          assert(SYSTEM.state.progress.read['marks.mjo:4']==nil,'duplicate native mark was retained')
          assert(SYSTEM.state.progress.read['marks.mjo:99'],'unknown offset was discarded')
          vm:step();SYSTEM.text.execute(vm,'text','fixture')
          assert(SYSTEM.state.current_text_read and next(SYSTEM.state.reading_positions)==nil)
          local saved=vm:export_state();assert(saved.threads[1].frames[1].native_line_read==true)
          SYSTEM.text.execute(vm,'ctrl','w')
          SYSTEM.state.progress.lines['exact-source:3']=nil
          SYSTEM.line_changed(vm,vm:frame())
          SYSTEM.text.execute(vm,'text','new unread fixture')
          assert(not SYSTEM.state.current_text_read,'new native line inherited the old page read flag')
          assert(next(SYSTEM.state.reading_positions)==nil,'native text generated offset marks')
        ''')
        cases.append({'runtime': kind, 'duplicate_removed': True, 'unknown_preserved': True,
                      'native_text_has_no_offset_marks': True, 'next_unread_stops_skip': True,
                      'line_read_state_in_checkpoint': True})
        # Idle migration also visits previously read scripts without loading
        # them into the live VM or mutating its script/read ownership.
        progress = lua.eval('''{read={['other.mjo:4']=true,['other.mjo:99']=true},
          lines={['other-source:3']=true},pictures={}}''')
        script = lua.eval('''{name='other.mjo',source_sha256='other-source',line_count=8,
          code={{0,0x83a,3},{4,0x840,'fixture'},{20,0x82c,0}}}''')
        migrated, _ = make_system(lua, progress=progress, readmark_script=lambda name: script)
        for _ in range(10):
            migrated['progress_maintenance'](lua.table())
        assert migrated['state']['progress']['read']['other.mjo:4'] is None
        assert migrated['state']['progress']['read']['other.mjo:99'] is True
        cases[-1]['unloaded_scripts_migrate_at_idle'] = True
        # A legacy profile can lack the script-visit table. Once its only
        # offset is retired, $is_read must still work after a cold restart.
        fixture = Fixture(kind)
        lua = fixture.lua
        policy = lua.table_from({'progress_codec': fixture.module('majiro_progress.lua')})
        def reopen():
            return fixture.stores.new(fixture.codec, fixture.host, 'a' * 64, None, policy)
        store = reopen()
        index = store.load_index(store)
        index.profile = lua.eval("""{progress={read={['old.mjo:4']=true},
          lines={['old-source:3']=true},pictures={}}}""")
        store.commit(store, index)
        script = lua.eval("""{name='old.mjo',source_sha256='old-source',line_count=8,
          code={{0,0x83a,3},{4,0x840,'fixture'}}}""")
        system, _ = make_system(lua, progress=store.load_index(store).profile.progress,
                                store=store, readmark_script=lambda name: script)
        system.progress_maintenance(lua.table())
        system.saves.flush(lua.eval('{globals={[0]={}}}'))
        cold = reopen()
        saved = cold.load_index(cold).profile.progress
        assert saved.read['old.mjo:4'] is None and saved.lines['old-source:3']
        restarted, _ = make_system(lua, progress=saved)
        assert restarted.providers['$is_read'](lua.table(), lua.table_from(['old.mjo'])) == 1
        cases[-1]['visit_after_last_offset_retired'] = True
        # Older system exports can have only pictures/lines, or a numeric
        # custom mark which cannot be parsed as a script and bytecode offset.
        marks = lua.eval("{lines={['source:1']=true}}")
        make_system(lua, progress=marks)
        assert marks.pictures is not None and marks.read is not None
        marks.read[42] = True
        legacy, _ = make_system(lua, progress=marks)
        assert legacy.state.progress.read[42] is True
        cases[-1]['partial_profile_and_unknown_keys_preserved'] = True
    return cases


if __name__ == "__main__":
    main()
