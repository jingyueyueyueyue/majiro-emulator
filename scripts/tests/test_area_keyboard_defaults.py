"""Original area-default page-key dispatch and production input regression."""
from pathlib import Path
import struct
import sys
from importlib import import_module

import unicorn
from unicorn import x86_const as reg
from lupa.lua51 import LuaRuntime

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / "convert")]
from port_common import ROOT, archive_dir, read_json, timestamp, write_json, sha256
from original_opcode import OpcodeOracle
from test_menu_focus_semantics import HARNESS
from original_x86 import Original

KEYS = ((33, 1), (34, 2), (132, 8), (133, 16), (147, 4))
COMBINATIONS = [(key,) for key, _ in KEYS] + [tuple(key for key, _ in KEYS)]
READ_KEYS = ((33, 8), (34, 16), (147, 32))


def original_read_masks():
    """Run the original mk_read; replace only its keyboard/value boundaries."""
    oracle = Original()
    uc = oracle.machine
    context = oracle.memory(bytes(0x5100))
    uc.mem_write(0x5D1A5C, struct.pack('<I', context))
    pressed, results = set(), []

    def boundary(uc, address, size, unused):
        esp = uc.reg_read(reg.UC_X86_REG_ESP)
        argument = struct.unpack('<I', oracle.read(esp + 4, 4))[0]
        if address == 0x44BC80:
            value = int(argument in pressed)
            pressed.discard(argument)
        else:
            results.append(argument)
            value = 0
        uc.reg_write(reg.UC_X86_REG_EAX, value)
        uc.reg_write(reg.UC_X86_REG_EIP, struct.unpack('<I', oracle.read(esp, 4))[0])
        uc.reg_write(reg.UC_X86_REG_ESP, esp + 4)

    hooks = [uc.hook_add(unicorn.UC_HOOK_CODE, boundary, begin=at, end=at)
             for at in (0x44BC80, 0x44EAB0)]
    rows = []
    try:
        for mouse in range(8):
            for key_mask in range(8):
                pressed.clear()
                pressed.update(key for index, (key, _) in enumerate(READ_KEYS) if key_mask & (1 << index))
                results.clear()
                for index in range(3):
                    uc.mem_write(context + 0x5038 + index * 4,
                                 struct.pack('<I', int(bool(mouse & (1 << index)))))
                oracle.call(0x441BF0, [])
                expected = mouse + sum(bit for index, (_, bit) in enumerate(READ_KEYS)
                                       if key_mask & (1 << index))
                assert results == [expected] and not pressed, (mouse, key_mask, results)
                rows.append({'mouse': mouse, 'keys': key_mask, 'value': expected})
    finally:
        for hook in hooks:
            uc.hook_del(hook)
    return rows


def original_wait_and_held_masks():
    """Exercise native held-state, wait and release-wait boundaries."""
    oracle = Original()
    uc = oracle.machine
    context = oracle.memory(bytes(0x5100))
    thread = oracle.memory(bytes(0x100))
    uc.mem_write(0x5D1A5C, struct.pack('<I', context))
    uc.mem_write(0x5D1A58, struct.pack('<I', thread))
    uc.mem_write(0x4DC36C, struct.pack('<I', 100))
    pressed, held, pushed = set(), set(), []

    def boundary(uc, address, size, unused):
        esp = uc.reg_read(reg.UC_X86_REG_ESP)
        argument = struct.unpack('<I', oracle.read(esp + 4, 4))[0]
        if address == 0x44BC80:
            value = int(argument in pressed)
        elif address == 0x44BC30:
            value = int(argument in held)
        else:
            pushed.append(argument)
            value = 0
        uc.reg_write(reg.UC_X86_REG_EAX, value)
        uc.reg_write(reg.UC_X86_REG_EIP, struct.unpack('<I', oracle.read(esp, 4))[0])
        uc.reg_write(reg.UC_X86_REG_ESP, esp + 4)

    hooks = [uc.hook_add(unicorn.UC_HOOK_CODE, boundary, begin=at, end=at)
             for at in (0x44BC80, 0x44BC30, 0x44EAB0)]
    rows = {'stat': [], 'wait': [], 'unwait': []}
    try:
        for mouse in range(8):
            for pages in range(4):
                held.clear()
                held.update(key for index, key in enumerate((130, 131, 136))
                            if mouse & (1 << index))
                held.update(key for index, key in enumerate((33, 34))
                            if pages & (1 << index))
                held.add(147)  # mk_stat deliberately does not include this key.
                pushed.clear()
                oracle.call(0x463440, [])
                expected = mouse + pages * 8
                assert pushed == [expected], (mouse, pages, pushed)
                rows['stat'].append({'mouse': mouse, 'keys': pages, 'value': expected})
            for keys in range(8):
                pressed.clear()
                pressed.update(key for index, (key, _) in enumerate(READ_KEYS)
                               if keys & (1 << index))
                for index in range(3):
                    uc.mem_write(context + 0x5038 + index * 4,
                                 struct.pack('<I', int(bool(mouse & (1 << index)))))
                uc.mem_write(thread + 0x48, bytes(4))
                pushed.clear()
                returned = oracle.call(0x441D40, [])
                expected = mouse + keys * 8
                assert pushed == ([expected] if expected else [])
                assert returned == (0 if expected else 1)
                rows['wait'].append({'mouse': mouse, 'keys': keys, 'value': expected})
            for special in (False, True):
                held.clear()
                held.update(key for index, key in enumerate((130, 131, 136))
                            if mouse & (1 << index))
                if special:
                    held.add(147)
                held.update((33, 34))  # Page keys do not block release-wait.
                uc.mem_write(thread + 0x48, bytes(4))
                pushed.clear()
                returned = oracle.call(0x441C80, [])
                blocked = bool(mouse or special)
                assert returned == int(blocked) and pushed == ([] if blocked else [0])
                rows['unwait'].append({'mouse': mouse, 'key147': special, 'blocked': blocked})
    finally:
        for hook in hooks:
            uc.hook_del(hook)
    return rows


def wait_and_held_runtime(source, expectations, flavor):
    lua = import_module('lupa.' + flavor).LuaRuntime(unpack_returned_tuples=True)
    lua.globals()['VM_SOURCE'] = (ROOT / 'player/runtime/majiro_vm.lua').read_text('utf8')
    lua.globals()['INPUT_SOURCE'] = source
    lua.globals()['MASKS'] = lua.table_from(expectations, recursive=True)
    lua.execute(HARNESS + """
      for _,row in ipairs(MASKS.stat)do
        local down={[147]=true}
        if row.keys%2==1 then down[33]=true end
        if row.keys>=2 then down[34]=true end
        poll({held_buttons=row.mouse,down=down})
        assert(call('$mk_stat',{})==row.value,'held mouse/page mask differs from original')
        assert(call('$mk_stat',{})==row.value,'held-state read consumed a key')
      end
      for _,row in ipairs(MASKS.wait)do
        vm.waiting=nil
        local keys={}
        for index,key in ipairs{33,34,147}do
          if math.floor(row.keys/2^(index-1))%2==1 then keys[key]=true end
        end
        poll({buttons=row.mouse,pressed=keys,held_buttons=0,down={}})
        local value,deferred=define_map['$mk_wait'](vm,{},true)
        if row.value==0 then
          assert(deferred and vm.waiting and vm.waiting.kind=='input')
        else
          assert(value==row.value and not deferred and not vm.waiting)
        end
        assert(call('$mk_read',{})==0,'completed wait replayed its mouse/key edge')
      end
      for _,key in ipairs{33,34,147}do
        poll({buttons=0,held_buttons=0,down={}})
        vm.waiting=nil
        local _,deferred=define_map['$mk_wait'](vm,{},true)
        assert(deferred)
        input.resume_wait(vm,vm.waiting)
        assert(vm.waiting,'empty input released wait')
        poll({pressed={[key]=true},down={}})
        input.resume_wait(vm,vm.waiting)
        assert(not vm.waiting and vm:pop()==(key==33 and 8 or key==34 and 16 or 32),
          'waiting source did not receive page/special-key mask')
      end
      for _,row in ipairs(MASKS.unwait)do
        local down={[33]=true,[34]=true}
        if row.key147 then down[147]=true end
        poll({buttons=7,held_buttons=row.mouse,down=down})
        vm.waiting=nil
        local value,deferred=define_map['$mk_unwait'](vm,{},true)
        if row.blocked then
          assert(deferred and vm.waiting and vm.waiting.kind=='input_release')
          input.resume_wait(vm,vm.waiting)
          assert(vm.waiting,'held input did not remain blocked')
          poll({buttons=0,held_buttons=0,down={}})
          input.resume_wait(vm,vm.waiting)
          assert(not vm.waiting and vm:pop()==0,'release wait did not return zero after lift')
        else
          assert(value==0 and not deferred and not vm.waiting)
        end
        assert(state.input.buttons==0,'release wait leaked click into the next menu')
      end
    """)


def poll_wait_integration():
    from audit_player_semantics import registered_providers
    lua, _, _, system = registered_providers()
    lua.globals()['SYSTEM'] = system
    lua.globals()['VM'] = lua.execute((ROOT/'player/runtime/majiro_vm.lua').read_text('utf8'))
    lua.globals()['OPS'] = lua.execute((ROOT/'player/tables/opcodes.lua').read_text('utf8'))
    lua.execute("""
      local script={name='input-wait.mjo',main=0,functions={},code={{0,0x191}}}
      local vm=VM.new{opcodes=OPS,loader=function()return script end,syscall=SYSTEM.invoke}
      vm:begin(script.name)
      SYSTEM.providers['$mk_wait'](vm,{},true)
      SYSTEM.poll(vm,{pressed={[34]=true},down={},held_buttons=0})
      assert(not vm.waiting and vm:pop()==16,'production poll lost PageDown wake')
      SYSTEM.poll(vm,{buttons=1,held_buttons=1,down={}})
      SYSTEM.providers['$mk_unwait'](vm,{},true)
      SYSTEM.poll(vm,{held_buttons=1,down={}})
      assert(vm.waiting and vm.waiting.kind=='input_release')
      SYSTEM.poll(vm,{held_buttons=0,down={}})
      assert(not vm.waiting and vm:pop()==0 and SYSTEM.state.input.buttons==0,
        'production poll did not release and clear a held menu click')
    """)


def read_masks_runtime(source, expectations, flavor):
    lua = import_module('lupa.' + flavor).LuaRuntime(unpack_returned_tuples=True)
    lua.globals()['VM_SOURCE'] = (ROOT / 'player/runtime/majiro_vm.lua').read_text('utf8')
    lua.globals()['INPUT_SOURCE'] = source
    lua.globals()['EXPECTATIONS'] = lua.table_from(expectations, recursive=True)
    lua.execute(HARNESS + """
      for _,row in ipairs(EXPECTATIONS)do
        local keys={[13]=true}
        for index,key in ipairs{33,34,147}do
          if math.floor(row.keys/2^(index-1))%2==1 then keys[key]=true end
        end
        poll({buttons=row.mouse,pressed=keys})
        assert(call('$mk_read',{})==row.value,'mk_read mouse/page-key mask differs from original')
        assert(call('$mk_read',{})==0,'mk_read replayed an already consumed edge')
        assert(call('$kb_read',{13})==1,'mk_read consumed an unrelated key')
        for _,key in ipairs{33,34,147}do
          assert(call('$kb_read',{key})==0,'mk_read page key leaked into another consumer')
        end
      end
      state.settings.keyboard_disabled=true
      poll({pressed={[34]=true}})
      assert(call('$mk_read',{})==0,'disabled keyboard delivered AUTO cancel')
      state.settings.keyboard_disabled=false;state.settings.mouse=false
      poll({buttons=2,pressed={[34]=true}})
      assert(call('$mk_read',{})==0,'disabled input delivered AUTO cancel')
    """)


def original(sample, keys, mouse=0):
    assert sample["exe_sha256"] == "139d1559bd83da7fa54cc8c4d30ccd45401bfba5e542c4762a5cf0e1e3b539a0"
    oracle = OpcodeOracle(sample)
    uc = oracle.machine
    captured, pushed = [], []

    def host(uc, address, size, unused):
        esp = uc.reg_read(reg.UC_X86_REG_ESP)
        value = 0
        if address == 0x460780:
            value = 12
        elif address == 0x460790:
            value = 15
        elif address == 0x4607f0:
            value = int(oracle.read_u32(esp + 4) in keys)
        elif address == 0x463640:
            pushed.append(oracle.read_u32(esp + 4))
        elif address == 0x455cb0:
            argc = oracle.read_u32(esp + 8)
            captured.append({"callback": oracle.read_u32(esp + 4),
                             "argc": argc,
                             "arguments": list(reversed(pushed[-argc:]))})
        uc.reg_write(reg.UC_X86_REG_EAX, value)
        uc.reg_write(reg.UC_X86_REG_EIP, oracle.read_u32(esp))
        uc.reg_write(reg.UC_X86_REG_ESP, esp + 4)

    hooks = [uc.hook_add(unicorn.UC_HOOK_CODE, host, begin=address, end=address)
             for address in (0x463640, 0x44d9e0, 0x460780, 0x460790,
                             0x460840, 0x461170, 0x4607f0, 0x455cb0, 0x461720)]
    oracle.write_u32(oracle.frame + 0x34, 400)
    for index, callback in enumerate((400, 500, 600)):
        oracle.write_u32(oracle.frame + 0x28 + index * 4, callback)
        oracle.write_u32(oracle.context + 0x5038 + index * 4, int(bool(mouse & (1 << index))))
    stop, esp = oracle.DATA + 0xff000, oracle.STACK + 0x8000
    uc.mem_write(esp, struct.pack("<3I", stop, 0, 0))
    uc.reg_write(reg.UC_X86_REG_ESP, esp)
    try:
        uc.emu_start(0x476f40, stop, count=20000, timeout=1000000)
        assert uc.reg_read(reg.UC_X86_REG_EIP) == stop
    finally:
        for hook in hooks:
            uc.hook_del(hook)
    flags = sum(bit for key, bit in KEYS if key in keys)
    if flags:
        expected = {"callback": 400, "argc": 3, "arguments": [12, 15, flags]}
    else:
        callback = next(callback for bit, callback in ((1, 400), (2, 500), (4, 600)) if mouse & bit)
        expected = {"callback": callback, "argc": 2, "arguments": [12, 15]}
    assert captured == [expected], captured
    return expected


def mouse_defaults_runtime(source, expectations):
    lua = LuaRuntime(unpack_returned_tuples=True)
    lua.globals()['VM_SOURCE'] = (ROOT / 'player/runtime/majiro_vm.lua').read_text('utf8')
    lua.globals()['INPUT_SOURCE'] = source
    lua.globals()['MOUSE_DEFAULTS'] = lua.table_from(expectations, recursive=True)
    lua.execute(HARNESS + """
      script.functions[#script.functions+1]={600,60}
      call('$areaevent_setdefault',{400,500,600,0})
      for _,row in ipairs(MOUSE_DEFAULTS)do
        calls={};poll({x=12.75,y=15.5,buttons=row.mouse,held_buttons=0});check()
        assert(#calls==1 and calls[1].offset==row.expected.callback/10,
          'mouse default callback differs from original left/right/middle priority')
        assert(#calls[1].args==2 and calls[1].args[1]==12 and calls[1].args[2]==15)
        calls={};check();assert(#calls==0,'mouse default replayed consumed click')
      end
    """)


def runtime(source, keys, expected):
    lua = LuaRuntime(unpack_returned_tuples=True)
    lua.globals()["VM_SOURCE"] = (ROOT / "player/runtime/majiro_vm.lua").read_text("utf8")
    lua.globals()["INPUT_SOURCE"] = source
    lua.globals()["KEYS"] = lua.table_from({key: True for key in keys})
    lua.globals()["FLAGS"] = expected["arguments"][2]
    lua.execute(HARNESS + """
      call('$areaevent_setdefault',{0,0,0,400})
      poll({x=12.75,y=15.5,pressed=KEYS});check()
      assert(#calls==1 and calls[1].offset==40,'missing page-key callback')
      local args=calls[1].args
      assert(#args==3 and args[1]==12 and args[2]==15 and args[3]==FLAGS)
      calls={};check()
      assert(#calls==0,'a consumed page-key edge must not replay forever')
    """)


def invariants(source):
    checks = {
        "keyboard_before_hover_and_preserves_click": """
          setarea(1);setarea(2);thread.areas[2].inside=true
          call('$areaevent_setdefault',{400,500,0,400})
          poll({x=12,y=15,buttons=1,pressed={[33]=true}});check()
          assert(#calls==1 and calls[1].offset==40 and #calls[1].args==3)
          assert(thread.areas[2].inside and not thread.areas[1].inside)
          assert(state.input.buttons==1)
        """,
        "disabled_keyboard": """
          state.settings.keyboard_disabled=true
          call('$areaevent_setdefault',{0,0,0,400})
          poll({pressed={[33]=true}});check();assert(#calls==0)
        """,
        "disabled_mouse_context": """
          state.settings.mouse=false
          call('$areaevent_setdefault',{0,0,0,400})
          poll({pressed={[33]=true}});check();assert(#calls==0)
        """,
        "absent_default_retains_key_for_other_source_read": """
          call('$areaevent_setdefault',{0,0})
          poll({pressed={[33]=true}});check()
          assert(#calls==0 and call('$kb_read',{33})==1)
        """,
        "missing_callback_is_error": """
          call('$areaevent_setdefault',{0,0,0,999999})
          poll({pressed={[33]=true}})
          local ok,why=pcall(check)
          assert(not ok and tostring(why):find('area callback not present',1,true))
        """,
    }
    for body in checks.values():
        lua = LuaRuntime(unpack_returned_tuples=True)
        lua.globals()["VM_SOURCE"] = (ROOT / "player/runtime/majiro_vm.lua").read_text("utf8")
        lua.globals()["INPUT_SOURCE"] = source
        lua.execute(HARNESS + body)
    return list(checks)


def main():
    folder = archive_dir("area_keyboard_defaults")
    sample = next(s for s in read_json(ROOT / "reports/opcode_dispatch.json")["samples"]
                  if s["sample"] == "magical_kanon2")
    report = {"timestamp": timestamp(), "status": "running", "cases": [],
              "device_accessed": False, "original_exe_sha256": sample["exe_sha256"],
              "scope": "actual original keyboard default boundary, exact flags/coordinates and portable key ownership",
              "evidence": str(folder.relative_to(ROOT))}
    try:
        expected = [original(sample, keys) for keys in COMBINATIONS]
        mouse_defaults = [{'mouse': mouse, 'expected': original(sample, (), mouse)}
                          for mouse in range(1, 8)]
        report['original_mouse_defaults'] = mouse_defaults
        read_masks = original_read_masks()
        wait_masks = original_wait_and_held_masks()
        report['original_mk_read'] = {'exe_sha256': Original.IDENTITY,
                                      'address': 0x441BF0, 'cases': read_masks}
        report['original_wait_and_held'] = {'exe_sha256': Original.IDENTITY,
            'addresses': {'stat': 0x463440, 'wait': 0x441D40, 'unwait': 0x441C80},
            'cases': wait_masks}
        for name in ("player/runtime/majiro_input.lua", "runtime/majiro_input.lua"):
            source = (ROOT / name).read_text("utf8")
            mouse_defaults_runtime(source, mouse_defaults)
            for keys, native in zip(COMBINATIONS, expected):
                runtime(source, keys, native)
                report["cases"].append({"runtime": name, "keys": keys,
                                        "original": native, "status": "passed"})
            report.setdefault("invariants", {})[name] = invariants(source)
            for flavor in ('lua51', 'luajit21'):
                read_masks_runtime(source, read_masks, flavor)
                wait_and_held_runtime(source, wait_masks, flavor)
                report.setdefault('mk_read_runtime', []).append({
                    'runtime': name, 'lua': flavor, 'comparisons': len(read_masks), 'status': 'passed'})
            report.setdefault("source_sha256", {})[name] = sha256(ROOT / name)
        poll_wait_integration()
        report['production_wait_poll'] = 'passed'
        source = (ROOT / "player/runtime/majiro_input.lua").read_text("utf8")
        old = source.replace("keyboard_flags=keyboard_flags+entry[2]", "keyboard_flags=0", 1)
        assert old != source
        try:
            runtime(old, COMBINATIONS[0], expected[0])
        except Exception as error:
            report["negative_control"] = {"missing_dispatch_rejected": True, "error": str(error)}
        else:
            raise AssertionError("missing keyboard default incorrectly passed")
        old_read = source.replace('value=value+entry[2];input.pressed[entry[1]]=nil',
                                  'value=value;input.pressed[entry[1]]=nil', 1)
        assert old_read != source
        try:
            read_masks_runtime(old_read, read_masks, 'lua51')
        except Exception as error:
            report['mk_read_negative_control'] = {'missing_page_keys_rejected': True, 'error': str(error)}
        else:
            raise AssertionError('missing mk_read page keys incorrectly passed')
        for label, old, run in (
            ('held_page_keys', source.replace('if input.down[33]then', 'if false then', 1),
             lambda value: wait_and_held_runtime(value, wait_masks, 'lua51')),
            ('wait_page_keys', source.replace('local value=read_mask()', 'local value=read()', 1),
             lambda value: wait_and_held_runtime(value, wait_masks, 'lua51')),
            ('release_wait', source.replace('if held_for_release()then', 'if false then', 1),
             lambda value: wait_and_held_runtime(value, wait_masks, 'lua51')),
            ('middle_default', source.replace('then slot=3 end', 'then slot=nil end', 1),
             lambda value: mouse_defaults_runtime(value, mouse_defaults)),
        ):
            assert old != source, label
            try:
                run(old)
            except Exception as error:
                report.setdefault('input_negative_controls', {})[label] = str(error)
            else:
                raise AssertionError(label + ' mutation incorrectly passed')
        report["status"] = "passed"
    except Exception as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/area_keyboard_defaults.json", report)
    print("Input masks: 6 key and 7 mouse defaults; 64 read, 32 held, 64 wait, 16 release-wait native cases; dual-Lua, negative controls and production poll passed")


if __name__ == "__main__":
    main()
