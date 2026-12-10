"""Reproduce Android's cloned native position index on SUMIRE chat.mjo loads."""
from __future__ import annotations

from importlib import import_module
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = next(path for path in ROOT.parents if (path / "games/MajiroGames/SUMIRE").is_dir())
sys.path.insert(0, str(ROOT / "scripts/convert"))
from majiro_arc import Archive
from majiro_mjo import Script
from port_common import archive_dir, sha256, timestamp, write_json

TARGET_OFFSET = 0x2F4C
DO_LOAD = 977051889


def run(flavor: str, source: dict) -> dict:
    lua = import_module("lupa." + flavor).LuaRuntime(unpack_returned_tuples=True)
    def module(name: str):
        return lua.execute((ROOT / "player/runtime" / name).read_text("utf8"))

    codec = module("majiro_codec.lua")
    vm_module = module("majiro_vm.lua")
    native_probe = lua.eval("""function(vm_module, codec, source, offset)
      local code=source.code
      local target
      for i=1,#code do
        local row=code[i]
        if row[1]==offset then target=i end
      end
      assert(target and code[target][3]==977051889 and code[target][4]==1,
        'SUMIRE chat.mjo target is not the expected $do_load syscall')
      local entry=source.main
      local entry_index
      for i=1,#code do if code[i][1]==entry then entry_index=i;break end end
      assert(entry_index,'SUMIRE chat.mjo entry missing')
      -- Android's compact decoder exposes a lazy native position map. Only
      -- previously queried positions are raw keys; lookups use its metatable.
      local positions={[entry]=entry_index}
      setmetatable(positions,{__index=function(map,key)
        if type(key)~='number' then return nil end
        local low,high=1,#code
        while low<=high do
          local middle=math.floor((low+high)/2)
          local at=code[middle][1]
          if at==key then rawset(map,key,middle);return middle
          elseif at<key then low=middle+1 else high=middle-1 end
        end
      end})
      source.positions=positions
      source.compact_native_bytes=4096
      assert(positions[offset]==target,'native position lookup fixture failed')
      positions[offset]=nil -- The saved frame's continuation was not cached.
      local cloned=codec.clone(source)
      assert(getmetatable(cloned.positions)==nil,'snapshot clone unexpectedly retained a metatable')
      local vm=vm_module.new{loader=function()return cloned end,opcodes={},syscall=function()return 0 end}
      local state={schema=1,threads={[1]={frames={{script='chat.mjo',offset=offset,
          stack_base=0,args={},locals={},system={}}},stack={},globals={}}},thread_id=1,
        scripts={{name='chat.mjo',sha256=source.source_sha256}},thread_order={1},
        next_thread=2,schedule_cursor=1,globals={[0]={},[1]={},[2]={}},libraries={},
        status='running',steps=0,unloaded_functions={}}
      vm:import_state(state)
      local frame=vm.frames[1]
      return {offset=offset,index=frame.index,restored_offset=frame.script.code[frame.index][1],
        rebuilt_map=getmetatable(frame.script.positions)~=nil,
        same_source_sha256=frame.script.source_sha256==source.source_sha256}
    end""")
    return native_probe(vm_module, codec, lua.table_from(source, recursive=True), TARGET_OFFSET)


def main() -> int:
    game = WORKSPACE / "games/MajiroGames/SUMIRE"
    members = {}
    for path in sorted(game.glob("*.arc"), key=lambda item: item.name.lower()):
        for member in Archive(path).members:
            if member.name.lower() == "chat.mjo":
                members.setdefault(sha256_bytes(member.read()), member)
    assert len(members) == 1, "SUMIRE chat.mjo copies differ across archives"
    member = next(iter(members.values()))
    raw = member.read()
    script = Script(member.name, raw)
    instruction = script.by_offset[TARGET_OFFSET]
    assert instruction.name == "syscallp" and instruction.operands == (DO_LOAD, 1), (
        "SUMIRE chat.mjo@00002f4c no longer calls $do_load")
    source = script.runtime_data()
    folder = archive_dir("sumire_checkpoint_source_position")
    rows = []
    for flavor in ("lua51", "luajit21"):
        result = run(flavor, source)
        assert result["restored_offset"] == TARGET_OFFSET and result["rebuilt_map"]
        assert result["same_source_sha256"]
        rows.append({"runtime": flavor, "result": dict(result.items())})
    report = {"status": "passed", "timestamp": timestamp(), "game": "SUMIRE",
        "script": member.name, "script_sha256": script.sha256, "offset": TARGET_OFFSET,
        "line": 629, "syscall": "$do_load", "runtimes": rows,
        "scope": "actual SUMIRE bytecode offset with Android-style lazy native position map cloned through the production snapshot codec",
        "device_accessed": False, "player_saves_used": False, "evidence": str(folder)}
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/sumire_checkpoint_positions.json", report)
    print(f"SUMIRE checkpoint positions: {len(rows)} Lua runtimes passed at chat.mjo@{TARGET_OFFSET:08x}")
    return 0


def sha256_bytes(data: bytes) -> str:
    import hashlib
    return hashlib.sha256(data).hexdigest()


if __name__ == "__main__":
    raise SystemExit(main())
