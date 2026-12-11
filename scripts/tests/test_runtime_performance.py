"""Behavior guards and bounded benchmarks for lazy assets, video and idle frames."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import time

from lua_bridge import create_lua
from test_screen_semantics import Portable
from audit_player_semantics import registered_providers

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json


def run():
    folder = archive_dir("runtime_performance")
    clock = [100]
    scheduler_lua, _, _, system=registered_providers(overrides={
        "now": lambda: clock[0], "event_driven_console": True,
    })
    scheduler_lua.globals()["SET_CLOCK"] = lambda value: clock.__setitem__(0, value)
    scheduler_lua.globals()["SYSTEM"]=system
    scheduler_lua.globals()["VM"]=scheduler_lua.execute(
        (ROOT/"player/runtime/majiro_vm.lua").read_text(encoding="utf8"))
    scheduler_lua.globals()["OPS"]=scheduler_lua.execute(
        (ROOT/"player/tables/opcodes.lua").read_text(encoding="utf8"))
    scheduler_lua.execute("""
      local script={name='wake.mjo',main=0,functions={{55,100}},
        code={{0,0x191},{2,0x82c,0},{100,0x191},{102,0x82c,100}}}
      local vm=VM.new{opcodes=OPS,loader=function()return script end,
        syscall=SYSTEM.invoke,wall_deadline=SYSTEM.wall_deadline}
      vm:begin(script.name)
      vm.waiting={kind='time',until_ms=1100}
      assert(SYSTEM.next_wake(vm)==250)
      SYSTEM.state.animation_active=true
      assert(SYSTEM.next_wake(vm)==16,'long source wait starved sprite animation')
      SYSTEM.state.animation_active=false
      assert(vm:spawn(55,{},false)==2)
      vm:select_thread(2);vm.waiting={kind='time',until_ms=107};vm:select_thread(1)
      vm.waiting={kind='input'}
      assert(SYSTEM.next_wake(vm)==7,'background timer hidden by main input wait')
      vm:select_thread(2);vm.waiting=nil;vm:select_thread(1)
      assert(SYSTEM.next_wake(vm)==1,'runnable background context overslept')
      vm:select_thread(2);vm.waiting={kind='yield'};vm:select_thread(1)
      assert(SYSTEM.next_wake(vm)==0,'background yield lost its bounded immediate wake')
      vm.threads[2].finished=true
      assert(SYSTEM.next_wake(vm)==100,'idle main context busy polled')
      SYSTEM.providers['$time_accera'](vm,{2})
      vm.waiting={kind='time',until_ms=110}
      assert(SYSTEM.next_wake(vm)==5,'virtual deadline did not convert to wall time')
      SYSTEM.providers['$time_accera'](vm,{0})
      assert(SYSTEM.next_wake(vm)==100,'stopped virtual clock spun')
      SYSTEM.providers['$time_accera'](vm,{1})
      local state=SYSTEM.state
      local frame=vm:frame()
      local row=frame.script.code[frame.index]
      frame.script.name='console.mjo'
      frame.script.source_sha256='1ce312f5bd1c69e18b919192b698682cfc703866f415b630fc5a05f56d2bdcee'
      row[1]=0xa8d0
      state.reading_wait=true;state.dirty=false
      vm.waiting={kind='time',until_ms=105,fast_interrupt=true}
      assert(SYSTEM.next_wake(vm)==50,'known manual console poll did not back off')
      SET_CLOCK(110)
      SYSTEM.poll(vm,{})
      assert(vm.waiting and SYSTEM.next_wake(vm)==40,'spurious host tick released the console poll')
      SYSTEM.poll(vm,{buttons=1})
      assert(not vm.waiting,'input did not wake the console poll')
      vm.waiting={kind='time',until_ms=115,fast_interrupt=true}
      assert(SYSTEM.next_wake(vm)==50)
      SYSTEM.poll(vm,{host_wake=true})
      assert(not vm.waiting,'media/Java wake waited for the old 5 ms timer')
      vm.waiting={kind='time',until_ms=115,fast_interrupt=true}
      state.settings.auto_mode=true
      assert(SYSTEM.next_wake(vm)==5,'AUTO lost its source deadline')
      state.settings.auto_mode=false
      state.animation_active=true
      assert(SYSTEM.next_wake(vm)==5,'animation lost its source deadline')
      state.animation_active=false
      frame.script.source_sha256='other'
      assert(SYSTEM.next_wake(vm)==5,'unreviewed script lost its source deadline')
    """)
    lua = create_lua()
    lua.globals()["CONFIGURATION"] = lua.execute(
        (ROOT / "player/runtime/player_configuration.lua").read_text(encoding="utf8"))
    lua.execute("""
      local reads,movie_reads=0,0
      HOST={
        identity=function()return 'fixture'end,
        asset_text=function()return 'return {detect=function()return {}end}'end,
        engine_requirements=function()return {}end,
        member_names=function()return {'majiro.env','one.rct','two.rc8','three.bmp'}end,
        resource_text=function()return 'CLIENT_WIDTH 800\\nCLIENT_HEIGHT 600\\n'end,
        image_metadata=function(name)reads=reads+1;return {width=17,height=9}end,
        movies=function()error('eager video catalogue')end,
        movie_asset=function(name)movie_reads=movie_reads+1
          if name=='opening.mpg'then return {file='movie/'..name,duration_ms=12345}end end}
      local data=CONFIGURATION.make()
      assert(reads==0 and movie_reads==0 and data.width==800)
      assert(data.image_metadata['absent.rct']==nil and reads==0)
      assert(data.image_metadata['one.rct'].height==9 and reads==1)
      assert(data.image_metadata['one.rct'].width==17 and reads==1)
      assert(data.image_metadata['three.bmp'].height==9 and reads==2)
      assert(data.movies['opening.mpg'].duration_ms==12345 and movie_reads==1)
      assert(data.movies['opening.mpg'].duration_ms==12345 and movie_reads==1)
      local next_generation=CONFIGURATION.image_metadata({['one.rct']=true})
      assert(next_generation['one.rct'].height==9 and reads==3)
    """)
    api = Portable(folder)
    try:
        api("create 1 800 600 0")
        api("fill 1 0 0 800 600 255")
        api("create 2 10 10 0")
        api("alpha 2 3 0")
        api("fill 2 0 0 10 10 65280")
        request = "present 1 screen\n2 0 0 10 10 0 0 1 1 0 0 0"
        response, first = api(request)
        assert response == "OK changed" and first[:4] == bytes((0, 255, 0, 255))
        started = time.perf_counter()
        for _ in range(200):
            assert api(request) == ("OK unchanged", b"")
        unchanged_ms = (time.perf_counter() - started) * 1000
        api("fill 3 0 0 10 10 255")
        response, hidden = api(request)
        assert response == "OK changed" and hidden[:4] == bytes((255, 0, 0, 255))
        api("checkpoint_begin")
        api("fill 3 0 0 10 10 0")
        assert api(request)[1] == first
        api("checkpoint_rollback")
        assert api(request)[1] == hidden, "rollback reused a stale composed screen"
        api("fill 3 0 0 10 10 0")
        moved = request.replace("10 10 0 0 1", "10 10 20 0 1")
        response, frame = api(moved)
        assert response == "OK changed" and frame[:4] == bytes((255, 0, 0, 255))
        assert frame[20 * 4:21 * 4] == bytes((0, 255, 0, 255))
        # A mutation inside a batch must invalidate the retained composition.
        command = "fill 2 0 0 10 10 16711680"
        api(f"batch\n{len(command)}\n{command}")
        assert api(moved)[1][20 * 4:21 * 4] == bytes((0, 0, 255, 255))
        # The output sink can also be written by ordinary PNG/render requests.
        # Shift right by one pixel across vector boundaries. A same-page blit
        # must sample its original row, including its final scalar remainder.
        source_colors = [((x * 61) & 255) + ((x * 23) & 255) * 256 for x in range(23)]
        for operation in ("paste", "modify"):
            for dest in (11, 12):
                api("reset")
                for handle in (11, 12):
                    api(f"create {handle} 23 1 0")
                for x, color in enumerate(source_colors):
                    api(f"set 11 {x} 0 {color}")
                if operation == "paste":
                    api(f"paste {dest} 11 0 0 21 1 1 0 1 1 0 0 0")
                else:
                    api(f"modify 11 0 0 21 1 {dest} 1 0 21 1 0 1 1")
                expected = source_colors.copy() if dest == 11 else [0] * 23
                expected[1:22] = source_colors[:21]
                assert [api(f"get {dest} {x} 0")[0] for x in range(23)] == [
                    f"OK {color}" for color in expected], (operation, dest)
        api("create 8 4 2 1")
        api("create 9 4 2 0")
        view = "presentview 8 0 0 0 screen"
        response, black = api(view)
        assert response == "OK changed" and black == bytes((0, 0, 0, 255)) * 8
        assert api("pixel 8 0 0")[0] == "OK 0 0 0 0"
        api("fill 9 0 0 4 2 255")
        for direct in ("png 9 screen", "renderfast 9 screen", "render 9 screen"):
            assert api(direct)[1] == bytes((255, 0, 0, 255)) * 8
            assert api(view) == ("OK changed", black)
        api("fill 9 0 0 1 1 0")
        assert api(view) == ("OK unchanged", b"")  # unrelated page edit
        for _ in range(2):
            try:
                api(view.replace("screen", "unavailable.png"))
            except ValueError as exc:
                assert "file output is unavailable" in str(exc)
            else:
                raise AssertionError("unchanged pixels suppressed output to a different target")
        assert api(view) == ("OK changed", black)
        api("create 10 2 4 0")
        assert api("presentview 10 0 0 0 screen") == ("OK changed", black)
        api("set 9 0 0 255")
        api("set 9 3 1 65280")
        response, zoom = api("presentzoom 9 0 0 0 2 screen")
        red, dark = bytes((255, 0, 0, 255)), bytes((0, 0, 0, 255))
        assert response == "OK changed" and zoom == (dark + red + red + dark) * 2
    finally:
        api.close()
    java_source = r"""
package org.majiro.player;
import java.nio.*;
import java.util.*;
public class MovieFrameChecks {
 public static void main(String[] args) {
  ByteBuffer b=ByteBuffer.allocateDirect(16);
  byte[] raw={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
  b.put(raw);b.position(5);
  int[] a=MovieFramePixels.pack(b,2,2,17);
  if(a[0]!=2||a[1]!=2||a[2]!=17||b.position()!=5)throw new AssertionError("header/owner position");
  ByteBuffer decoded=ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN);
  for(int i=3;i<a.length;i++)decoded.putInt(a[i]);
  if(!Arrays.equals(decoded.array(),new byte[]{9,10,11,12,13,14,15,16,1,2,3,4,5,6,7,8}))
   throw new AssertionError("RGBA order/vertical flip/alpha");
  b.put(0,(byte)99);
  if(a[5]!=0x04030201)throw new AssertionError("published frame mutated");
  try{MovieFramePixels.pack(b,3,2,0);throw new AssertionError("truncated buffer");}
  catch(IllegalArgumentException expected){}
  try{MovieFramePixels.pack(b,-1,2,0);throw new AssertionError("negative dimensions");}
  catch(IllegalArgumentException expected){}
  System.out.println("{\"status\":\"passed\",\"checks\":5}");
 }
}
"""
    source = folder / "MovieFrameChecks.java"
    source.write_text(java_source, encoding="utf8")
    java = Path(read_json(ROOT / "reports/android_toolchain.json")["java"]) / "bin"
    for name, command in (
        ("compile", [str(java / "javac.exe"), "-d", str(folder), str(source),
                     str(ROOT / "player/android/src/org/majiro/player/MovieFramePixels.java")]),
        ("run", [str(java / "java.exe"), "-cp", str(folder), "org.majiro.player.MovieFrameChecks"]),
    ):
        result = subprocess.run(command, capture_output=True, timeout=30)
        (folder / (name + ".txt")).write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(name + ": " + result.stderr.decode("utf8", "replace"))
    report = {
        "status": "passed", "timestamp": timestamp(), "lazy_asset_checks": 9,
        "scheduler_checks": 8,
        "video_transfer_checks": 5, "idle_present_calls": 200,
        "idle_present_ms": round(unchanged_ms, 3),
        "scope": "production Lua configuration, portable page composition and Java video byte packing",
        "device_accessed": False,
        "source_sha256": {name: sha256(ROOT / name) for name in (
            "player/runtime/player_configuration.lua", "player/runtime/majiro_syscalls.lua",
            "player/native/majiro_pixels.cpp",
            "player/core/portable_pixels_wrapper.inc",
            "player/android/src/org/majiro/player/MovieFramePixels.java")},
        "evidence": str(folder),
    }
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/runtime_performance_tests.json", report)
    print(json.dumps(report, ensure_ascii=True))
    return report


if __name__ == "__main__":
    run()
