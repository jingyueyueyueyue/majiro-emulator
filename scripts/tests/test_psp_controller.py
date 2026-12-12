"""Verify the production PSP input provider, SDL ownership and Lua snapshot ABI."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("convert", "build")]
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from build_player_core import msvc_environment


CPP = r'''
#include "psp_controller.hpp"
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include "direct_pointer.hpp"
// CONSTANTS
using SDL_JoystickID=int;
using SDL_GamepadButton=int;
struct SDL_Gamepad{int id;};
struct Pad{SDL_Gamepad handle;std::set<int> buttons;int16_t x=0,y=0;bool fail=false;};
std::map<int,Pad> pads;
bool enumerate_fail=false;
int opens=0,closes=0;
SDL_JoystickID* SDL_GetGamepads(int* count){
 if(enumerate_fail){*count=0;return nullptr;}
 *count=int(pads.size());auto ids=static_cast<int*>(std::calloc(pads.size()+1,sizeof(int)));
 int i=0;for(auto& row:pads)ids[i++]=row.first;return ids;
}
void SDL_free(void* value){std::free(value);}
SDL_Gamepad* SDL_OpenGamepad(int id){++opens;return pads.at(id).fail?nullptr:&pads.at(id).handle;}
void SDL_CloseGamepad(SDL_Gamepad*){++closes;}
bool SDL_GetGamepadButton(SDL_Gamepad* pad,int key){return pads.at(pad->id).buttons.count(key)!=0;}
int16_t SDL_GetGamepadAxis(SDL_Gamepad* pad,int axis){return axis==SDL_GAMEPAD_AXIS_LEFTX?pads.at(pad->id).x:pads.at(pad->id).y;}
std::map<int,bool> key_down;
std::map<int,int> physical_keys;
majiro::psp_host::Controller psp_controller;
std::map<SDL_JoystickID,SDL_Gamepad*> psp_gamepads;
bool psp_input_focused=true;
// PROVIDER
struct SDL_Event{
 int type=0;struct{int windowID=1;}render,window;
 struct{int code=0;}user;
 struct{float x=0,y=0;int which=0;}motion;
 struct{float x=0,y=0;int button=0,which=0;}button;
 struct{float x=0,y=0;uint64_t touchID=0,fingerID=0;int windowID=1;}tfinger;
 struct{float x=0,y=0;uint64_t which=0;int windowID=1;}ptouch,pmotion,pproximity;
 struct{float y=0;int direction=0;}wheel;
 struct{int key=0;bool repeat=false;}key;
};
std::vector<SDL_Event> queue;size_t cursor=0;
bool SDL_PollEvent(SDL_Event* e){if(cursor==queue.size())return false;*e=queue[cursor++];return true;}
int SDL_GetWindowID(int){return 1;}
void SDL_ConvertEventToRenderCoordinates(int,SDL_Event*){}
using SDL_RendererLogicalPresentation=int;
bool SDL_GetRenderLogicalPresentation(int,int* w,int* h,int* mode){*w=1280;*h=720;*mode=-1;return true;}
bool SDL_GetRenderOutputSize(int,int* w,int* h){*w=1280;*h=720;return true;}
const char* SDL_GetError(){return "viewport query failed";}
void need(bool ok,const char* error){if(!ok)throw std::runtime_error(error);}
uint64_t SDL_GetTicks(){return 100;}
struct{
 std::string last_event;std::vector<int> events;int reuploads=0;
 void event(int type){events.push_back(type);last_event=std::to_string(type);}
 void reupload(){++reuploads;}
 void redraw(){++reuploads;}
}presentation;
uint64_t shared_scene_epoch=0;
std::vector<int> reset_requests;
// Observe reset routing and scene invalidation at the input boundary; the
// separate render recovery suite checks real retained pixels and GL teardown.
void reset_presentation(int type){reset_requests.push_back(type);presentation.event(type);++shared_scene_epoch;}
void debug(std::string){}
int renderer=0,window=0,held=0,buttons=0,input_activity=0;
const int host_event=9999;
bool display_frame=false,host_wake=false;
// Match the host wake and suspend callbacks used by the extracted SDL loop.
struct JNIEnv{};JNIEnv fixture_env;JNIEnv* env=nullptr;void* lua=nullptr;
int suspend_calls=0;
void* SDL_GetAndroidJNIEnv(){return &fixture_env;}
void lua_getglobal(void*,const char* name){assert(std::string(name)=="PLAYER_SUSPEND");}
bool lua_isfunction(void*,int){return true;}
int lua_pcall(void*,int,int,int){++suspend_calls;return 0;}
void check_lua(void*,int status){if(status)throw std::runtime_error("fixture suspend failure");}
void lua_pop(void*,int){}
struct LogicExecutor{template<typename F>void run(F task){task();}}fixture_executor;
LogicExecutor* logic_executor=&fixture_executor;
int screen_width=1280,screen_height=720,logical_w=1280,logical_h=720;
majiro::android_host::DirectPointer direct_pointer;
bool quit=false,paused=false,render_paused=false;uint64_t paused_at=0,began=0;
float x=0,y=0;std::vector<int> pressed;
void process(){SDL_Event event;cursor=0;pressed.clear();buttons=input_activity=0;
display_frame=host_wake=false;
// LOOP
queue.clear();}
SDL_Event event(int type,int key=0,bool repeat=false){SDL_Event e;e.type=type;e.key.key=key;e.key.repeat=repeat;return e;}
int checks=0;
void check(bool condition){++checks;if(!condition)throw std::runtime_error("check "+std::to_string(checks));}
auto sample(){return sample_psp_controller();}
void key(int type,int keycode,bool repeat=false){queue={event(type,keycode,repeat)};process();}
void lifecycle_checks(){
 const auto keys_before=physical_keys;
 auto tick=event(host_event);tick.user.code=1;
 queue={tick};process();
 check(display_frame&&!host_wake&&pressed.empty()&&physical_keys==keys_before);
 queue={event(host_event)};process();
 check(host_wake&&!display_frame&&pressed.empty()&&physical_keys==keys_before);
 for(int type:{SDL_EVENT_RENDER_DEVICE_RESET,SDL_EVENT_RENDER_TARGETS_RESET}){
  for(int id:{0,1,2}){
   auto next=event(type);next.render.windowID=id;
   const auto before=shared_scene_epoch,requests=uint64_t(reset_requests.size()),events=uint64_t(presentation.events.size());
   const int uploads=presentation.reuploads;
   queue={next};process();
   const uint64_t expected=id==2?0:1;
   check(shared_scene_epoch==before+expected&&reset_requests.size()==requests+expected&&presentation.events.size()==events+expected);
   check(presentation.reuploads==uploads);
   if(expected)check(reset_requests.back()==type&&presentation.events.back()==type);
  }
 }
 for(int type:{SDL_EVENT_WINDOW_EXPOSED,SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED}){
  for(int id:{0,1,2}){
   auto next=event(type);next.window.windowID=id;
   const auto before=shared_scene_epoch,requests=uint64_t(reset_requests.size()),events=uint64_t(presentation.events.size());
   const int uploads=presentation.reuploads;
   queue={next};process();
   check(shared_scene_epoch==before+(id==1?1:0)&&presentation.reuploads==uploads+(id==1?1:0));
   check(reset_requests.size()==requests&&presentation.events.size()==events);
  }
 }
 paused=render_paused=true;psp_input_focused=false;
 const auto before=shared_scene_epoch,requests=uint64_t(reset_requests.size());
 queue={event(SDL_EVENT_DID_ENTER_FOREGROUND)};process();
 check(!paused&&!render_paused&&psp_input_focused);
 check(shared_scene_epoch==before+1&&reset_requests.size()==requests+1&&reset_requests.back()==SDL_EVENT_DID_ENTER_FOREGROUND&&presentation.events.back()==SDL_EVENT_DID_ENTER_FOREGROUND);
 for(int id:{0,1,2}){
  auto next=event(SDL_EVENT_RENDER_DEVICE_LOST);next.render.windowID=id;
  const auto epoch=shared_scene_epoch,count=reset_requests.size();bool threw=false;
  queue={next};
  try{process();}catch(const std::runtime_error& error){threw=std::string(error.what()).find("permanently lost")!=std::string::npos;}
  check(threw==(id!=2));check(shared_scene_epoch==epoch&&reset_requests.size()==count);
 }
 queue.clear();
}
int main(){
 auto first=sample();check(first.sequence==1&&first.poll_result==1&&first.buttons==0&&first.x==128&&first.y==128&&first.sources==0x101);
 key(SDL_EVENT_KEY_DOWN,'q');key(SDL_EVENT_KEY_DOWN,SDLK_DOWN);
 auto combo=sample();check(combo.buttons==0x140&&key_down[81]&&key_down[40]);
 for(int n=0;n<8;++n){process();auto held_sample=sample();check(held_sample.buttons==0x140&&pressed.empty()&&held_sample.sequence==combo.sequence+1+n);}
 key(SDL_EVENT_KEY_DOWN,'q',true);check(pressed.empty()&&sample().buttons==0x140);
 key(SDL_EVENT_KEY_UP,'q');check(sample().buttons==0x40);
 key(SDL_EVENT_KEY_UP,SDLK_DOWN);check(sample().buttons==0&&physical_keys.empty());
 const int mapping[][2]={{SDLK_BACKSPACE,1},{SDLK_TAB,8},{SDLK_UP,0x10},{SDLK_RIGHT,0x20},
  {SDLK_DOWN,0x40},{SDLK_LEFT,0x80},{'q',0x100},{'w',0x200},{'s',0x1000},{'a',0x8000},
  {'z',0x2000},{SDLK_RETURN,0x2000},{'x',0x4000},{SDLK_ESCAPE,0x4000},{SDLK_SPACE,0x4000}};
 for(const auto& row:mapping){
  key(SDL_EVENT_KEY_DOWN,row[0]);check(sample().buttons==uint32_t(row[1])&&pressed.size()==1);
  key(SDL_EVENT_KEY_DOWN,row[0],true);check(sample().buttons==uint32_t(row[1])&&pressed.empty());
  key(SDL_EVENT_KEY_UP,row[0]);check(sample().buttons==0&&pressed.empty());
 }
 key(SDL_EVENT_KEY_DOWN,'z');key(SDL_EVENT_KEY_DOWN,SDLK_RETURN);key(SDL_EVENT_KEY_UP,'z');check(sample().buttons==0x2000);
 key(SDL_EVENT_KEY_UP,SDLK_RETURN);check(sample().buttons==0);
 for(const auto& owners:std::vector<std::vector<int>>{{SDLK_LCTRL,SDLK_RCTRL,17},{SDLK_LSHIFT,SDLK_RSHIFT,16},{SDLK_LALT,SDLK_RALT,18}}){
  queue={event(SDL_EVENT_KEY_DOWN,owners[0]),event(SDL_EVENT_KEY_DOWN,owners[1]),event(SDL_EVENT_KEY_UP,owners[0])};process();
  check(key_down[owners[2]]&&pressed.size()==1);
  key(SDL_EVENT_KEY_UP,owners[1]);check(!key_down[owners[2]]&&physical_keys.empty());
 }
 for(int lose:{SDL_EVENT_WINDOW_FOCUS_LOST,SDL_EVENT_WILL_ENTER_BACKGROUND}){
  const int before_suspend=suspend_calls;
  queue={event(SDL_EVENT_KEY_DOWN,'q'),event(SDL_EVENT_KEY_DOWN,SDLK_DOWN),event(lose)};process();
  auto unfocused=sample();check(unfocused.buttons==0&&unfocused.poll_result==1&&unfocused.sources==1&&physical_keys.empty()&&pressed.empty());
  if(lose==SDL_EVENT_WILL_ENTER_BACKGROUND){
   check(paused&&render_paused&&env==&fixture_env&&suspend_calls==before_suspend+1);
   queue={event(lose)};process();
   check(suspend_calls==before_suspend+1);
  }else check(suspend_calls==before_suspend);
  queue={event(SDL_EVENT_KEY_DOWN,'q'),event(SDL_EVENT_KEY_DOWN,SDLK_DOWN,true)};process();check(physical_keys.empty()&&sample().buttons==0);
  queue={event(SDL_EVENT_DID_ENTER_FOREGROUND),event(SDL_EVENT_WINDOW_FOCUS_GAINED),event(SDL_EVENT_KEY_DOWN,'q',true)};process();
  check(sample().buttons==0&&physical_keys.empty());
  key(SDL_EVENT_KEY_DOWN,'q');check(sample().buttons==0x100);key(SDL_EVENT_KEY_UP,'q');
 }
 pads[9]={{9},{SDL_GAMEPAD_BUTTON_NORTH},32767,-32768,false};
 pads[2]={{2},{SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,SDL_GAMEPAD_BUTTON_DPAD_DOWN},-32768,32767,false};
 auto pad_sample=sample();check(pad_sample.buttons==0x1140&&pad_sample.x==0&&pad_sample.y==255&&pad_sample.sources==0x103&&opens==2);
 key(SDL_EVENT_KEY_DOWN,'w');check(sample().buttons==0x1340);key(SDL_EVENT_KEY_UP,'w');
 const int pad_map[][2]={{SDL_GAMEPAD_BUTTON_BACK,1},{SDL_GAMEPAD_BUTTON_START,8},{SDL_GAMEPAD_BUTTON_DPAD_UP,0x10},
  {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,0x20},{SDL_GAMEPAD_BUTTON_DPAD_DOWN,0x40},{SDL_GAMEPAD_BUTTON_DPAD_LEFT,0x80},
  {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,0x100},{SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,0x200},{SDL_GAMEPAD_BUTTON_NORTH,0x1000},
  {SDL_GAMEPAD_BUTTON_EAST,0x2000},{SDL_GAMEPAD_BUTTON_SOUTH,0x4000},{SDL_GAMEPAD_BUTTON_WEST,0x8000}};
 pads[9].buttons.clear();for(const auto& row:pad_map){pads[2].buttons={row[0]};check(sample().buttons==uint32_t(row[1]));}
 pads[2].x=0;pads[2].y=0;check(sample().x==128&&sample().y==128);
 pads.erase(2);check(sample().x==255&&sample().y==0&&closes==1);
 pads.erase(9);check(sample().sources==0x101&&sample().x==128&&closes==2);
 pads[4]={{4},{},0,0,true};auto open_failed=sample();check(open_failed.poll_result==-1&&open_failed.buttons==0&&open_failed.x==128);
 pads.erase(4);key(SDL_EVENT_KEY_DOWN,'q');enumerate_fail=true;
 auto failed=sample();check(failed.poll_result==-1&&failed.buttons==0&&failed.x==128&&failed.y==128);
 enumerate_fail=false;check(sample().poll_result==1&&sample().buttons==0x100);
 const int before_lifecycle=checks;lifecycle_checks();
 std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<",\"lifecycle_boundary_checks\":"<<checks-before_lifecycle<<"}";
}
'''


def cpp_test(folder: Path) -> dict:
    text = (ROOT / "player/android/game_host.cpp").read_text("utf8")
    start = text.index("            while (SDL_PollEvent(&event))")
    loop = text[start:text.index("            if(quit)break;", start)]
    start = text.index("majiro::psp_host::ControllerSample sample_psp_controller()")
    provider = text[start:text.index("bool cursor_warp_pending", start)]
    constants = sorted(set(re.findall(r"\bSDL(?:K)?_[A-Z_0-9]+\b", loop + provider)))
    definitions = "\n".join(f"constexpr int {name}={1000+i};" for i, name in enumerate(constants))
    source = folder / "20261201_psp_controller.cpp"
    source.write_text(CPP.replace("// CONSTANTS", definitions).replace("// PROVIDER", provider)
                      .replace("// LOOP", loop), encoding="utf8")
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "20261201_psp_controller.exe"
    command = [str(compiler), "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I" + str(ROOT / "player/android"),
               str(source), "/Fe:" + str(binary), "/Fo:" + str(folder / "20261201_psp_controller.obj")]
    try:
        result = subprocess.run(command, cwd=folder, env=env, capture_output=True, timeout=60)
        (folder / "20261201_cpp_compile.txt").write_bytes(result.stdout + result.stderr)
        assert result.returncode == 0, result.stdout.decode("utf8", errors="replace")
        result = subprocess.run([str(binary)], cwd=folder, capture_output=True, timeout=15)
        (folder / "20261201_cpp_run.txt").write_bytes(result.stdout + result.stderr)
        assert result.returncode == 0, (result.stdout + result.stderr).decode("utf8", errors="replace")
        return json.loads(result.stdout)
    finally:
        for pattern in ("*.exe", "*.obj", "*.pdb", "*.ilk"):
            for path in folder.glob(pattern):
                assert path.resolve().is_relative_to(folder.resolve())
                path.unlink()


def lua_test() -> dict:
    from lupa.lua51 import LuaRuntime
    lua = LuaRuntime(unpack_returned_tuples=True)
    module = lua.execute((ROOT / "player/runtime/majiro_input.lua").read_text("utf8"))
    providers = {}
    state = lua.table_from({"settings": lua.table_from({"mouse": True})})
    runtime = module.install(lambda name, fn: providers.__setitem__(name, fn), state,
                             lua.table_from({"now": lambda: 0}), None)
    checks = 0
    def check(value):
        nonlocal checks
        checks += 1
        assert value, checks
    def call(field):
        return providers[0xA4C9C1EA](None, lua.table_from([field]))
    def rejected(fn):
        try: fn()
        except Exception: check(True)
        else: raise AssertionError("Invalid controller access accepted")
    def event(sequence=10, buttons=0x140, x=127, y=129, result=1, sources=0x101):
        return lua.table_from({"psp_controller": lua.table_from({"sequence": sequence, "buttons": buttons,
            "analog_x": x, "analog_y": y, "poll_result": result, "source_flags": sources}),
            "down": lua.table_from({81: True, 40: True}), "pressed": lua.table_from({81: True})})
    rejected(lambda: call(1))
    check(call(0) == 0)
    check([call(n) for n in range(1, 6)] == [0, 128, 128, -1, 0])
    runtime.sample(event())
    check(call(0) == 10)
    check([call(n) for n in range(1, 6)] == [0x140, 127, 129, 1, 0x101])
    check(providers["$kb_read"](None, lua.table_from([81])) == 1)
    check(providers["$kb_read"](None, lua.table_from([81])) == 0)
    check(call(1) == 0x140)
    runtime.sample(event(11, 0x2000, 0, 255))
    check([call(n) for n in range(1, 6)] == [0x140, 127, 129, 1, 0x101])
    check(call(0) == 11 and call(1) == 0x2000 and call(2) == 0 and call(3) == 255)
    state.settings.mouse = False
    state.settings.keyboard_disabled = True
    runtime.sample(event(12))
    check(call(0) == 12 and call(1) == 0x140)
    check(providers["$kb_read"](None, lua.table_from([81])) == 0)
    runtime.sample(lua.table())
    check(call(1) == 0x140)
    check(call(0) == 12 and [call(n) for n in range(1, 6)] == [0, 128, 128, -1, 0])
    runtime.sample(event(0xFFFFFFFF, 0, 128, 128, -1, 0))
    check(call(0) == -1 and call(4) == -1)
    runtime.sample(event(0, 0, 128, 128))
    check(call(0) == 0)
    for field in (-1, 6, 0.5, "1", True): rejected(lambda field=field: call(field))
    for field, value in (("sequence", -1), ("buttons", 2**32), ("analog_x", 256), ("analog_y", -1),
                         ("poll_result", 1.5), ("source_flags", None)):
        malformed = event(20)
        malformed.psp_controller[field] = value
        rejected(lambda malformed=malformed: runtime.sample(malformed))
        check(call(0) == 0 and call(1) == 0)
    return {"status": "passed", "checks": checks, "runtime": "Lua 5.1"}


def syntax_test(folder: Path, sdk: Path) -> dict:
    compiler = sdk / "ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
    command = [str(compiler), "--target=aarch64-linux-android26", "-std=c++20", "-fsyntax-only", "-DMAJIRO_DEBUG_BRIDGE",
        "-I" + str(ROOT / "player/core"), "-I" + str(ROOT / "references/player/lua/src"),
        "-I" + str(ROOT / "references/player/SDL3/include"), str(ROOT / "player/android/game_host.cpp")]
    result = subprocess.run(command, cwd=folder, capture_output=True, timeout=60)
    (folder / "20261201_android_syntax.txt").write_bytes(result.stdout + result.stderr)
    assert result.returncode == 0, (result.stdout + result.stderr).decode("utf8", errors="replace")
    return {"status": "passed", "target": "aarch64-linux-android26", "linked": False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, help="Also compile production host syntax against real NDK/SDL headers")
    args = parser.parse_args()
    folder = archive_dir("psp_controller")
    sources = ("player/android/game_host.cpp", "player/android/psp_controller.hpp", "player/runtime/majiro_input.lua",
               "scripts/tests/test_psp_controller.py")
    hashes = {name: sha256(ROOT / name) for name in sources}
    report = {"timestamp": timestamp(), "cpp": cpp_test(folder), "lua": lua_test()}
    if args.sdk: report["android_syntax"] = syntax_test(folder, args.sdk)
    assert hashes == {name: sha256(ROOT / name) for name in sources}, "production source changed during verification"
    report.update(status="passed", device_accessed=False, apk_built=False,
        scope="Production SDL event loop, gamepad enumeration/mapping, controller header and Lua input module; observed reset/reupload boundaries",
        limits="GL context/resource retirement is covered by test_render_pipeline_recovery.py; actual Android lifecycle remains device verification",
        build_artifacts_removed=True, source_sha256=hashes, evidence=str(folder.relative_to(ROOT)))
    write_json(folder / "20261201_psp_controller_tests.json", report)
    write_json(ROOT / "reports/psp_controller_tests.json", report)
    print(json.dumps(report, ensure_ascii=True))


if __name__ == "__main__": main()
