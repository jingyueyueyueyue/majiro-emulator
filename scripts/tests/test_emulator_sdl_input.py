"""Compile and execute the production SDL event loop against deterministic events."""
from pathlib import Path
import argparse
import json
import re
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1]/"convert"),
               str(Path(__file__).resolve().parents[1]/"build")]
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json
from build_player_core import msvc_environment


def original_wheel():
    from original_opcode import OpcodeOracle
    from unicorn import x86_const as reg
    import unicorn
    sample=next(s for s in read_json(ROOT/"reports/opcode_dispatch.json")["samples"]
                if s["sample"]=="magical_kanon2")
    assert sample["exe_sha256"]=="139d1559bd83da7fa54cc8c4d30ccd45401bfba5e542c4762a5cf0e1e3b539a0"
    oracle=OpcodeOracle(sample)
    uc=oracle.machine
    def timer(machine,address,size,unused):
        stack=machine.reg_read(reg.UC_X86_REG_ESP)
        machine.reg_write(reg.UC_X86_REG_EAX,100)
        machine.reg_write(reg.UC_X86_REG_EIP,oracle.read_u32(stack))
        machine.reg_write(reg.UC_X86_REG_ESP,stack+4)
    hook=uc.hook_add(unicorn.UC_HOOK_CODE,timer,begin=0x44f550,end=0x44f550)
    rows=[]
    try:
        for delta,expected in ((120,[33]),(-120,[34]),(0,[])):
            oracle.write_u32(0x548c0c,0);oracle.write_u32(0x548c10,0)
            uc.reg_write(reg.UC_X86_REG_ESP,oracle.STACK+0x8000)
            uc.reg_write(reg.UC_X86_REG_EDI,0x20a)
            uc.reg_write(reg.UC_X86_REG_ESI,(delta&0xffff)<<16)
            uc.emu_start(0x460d4f,0x460bac,count=1000)
            assert uc.reg_read(reg.UC_X86_REG_EIP)==0x460bac
            keys=[key for key in (33,34)if oracle.read_u32(0x548b88+key*4)==100]
            assert keys==expected,(delta,keys)
            rows.append({"wheel_delta":delta,"keys":keys})
    finally:uc.hook_del(hook)
    return {"exe_sha256":sample["exe_sha256"],"cases":rows}


def virtual_key_block(text):
    start = text.index("const int virtual_keys[]=")
    end = "pressed.push_back(virtual_keys[index]);"
    return text[start:text.index(end, start) + len(end)]


def run(host_only=False):
    source = ROOT/"player/android/game_host.cpp"
    source_hash = sha256(source)
    text = source.read_text("utf8")
    start = text.index("            while (SDL_PollEvent(&event))")
    block = text[start:text.index("            if(quit)break;", start)]
    virtual_block = virtual_key_block(text)
    constants = sorted(set(re.findall(r"\bSDL(?:K)?_[A-Z_0-9]+\b", block)))
    stub = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <stdexcept>
#include <iostream>
#include "direct_pointer.hpp"
// CONSTANTS
struct SDL_Event{
 int type=0;
 struct{int code=0;}user;
 struct{int windowID=1;}render,window;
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
int viewport_width=1280,viewport_height=720,viewport_mode=-1;
bool SDL_GetRenderLogicalPresentation(int,int* w,int* h,int* mode){
 *w=viewport_width;*h=viewport_height;*mode=viewport_mode;return true;
}
bool SDL_GetRenderOutputSize(int,int* w,int* h){*w=3200;*h=2136;return true;}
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
// Observe the host reset boundary. Real GL resource retirement and retained
// scene recovery are exercised by test_render_pipeline_recovery.py.
void reset_presentation(int type){reset_requests.push_back(type);presentation.event(type);++shared_scene_epoch;}
void debug(std::string){}
int renderer=0,window=0,held=0,buttons=0,input_activity=0;
const int host_event=9999;bool display_frame=false,host_wake=false;
struct JNIEnv{};JNIEnv fixture_env;JNIEnv* env=nullptr;void* lua=nullptr;
int suspend_calls=0;
void* SDL_GetAndroidJNIEnv(){return &fixture_env;}
void lua_getglobal(void*,const char* name){assert(std::string(name)=="PLAYER_SUSPEND");++suspend_calls;}
bool lua_isfunction(void*,int){return true;}
int lua_pcall(void*,int,int,int){return 0;}
void check_lua(void*,int status){if(status)throw std::runtime_error("fixture suspend failure");}
void lua_pop(void*,int){}
struct LogicExecutor{template<typename F>void run(F task){task();}}fixture_executor;
LogicExecutor* logic_executor=&fixture_executor;
int screen_width=1280,screen_height=720,logical_w=1280,logical_h=720;
majiro::android_host::DirectPointer direct_pointer;
bool quit=false,paused=false,render_paused=false,psp_input_focused=true;uint64_t paused_at=0,began=0;
float x=0,y=0;std::vector<int> pressed;std::map<int,bool> key_down;std::map<int,int> physical_keys;
void process(){SDL_Event event;cursor=0;
// LOOP
queue.clear();
}
SDL_Event event(int type,int key=0){SDL_Event e;e.type=type;e.key.key=key;return e;}
void virtual_process(int keys){
// TOUCH KEYS
}
int lifecycle_checks(){
 int checks=0;
 auto check=[&](bool ok){++checks;if(!ok)throw std::runtime_error("SDL lifecycle boundary "+std::to_string(checks));};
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
 queue.clear();return checks;
}
int pointer_viewport_checks(){
 int checks=0;
 auto check=[&](bool ok){++checks;if(!ok)throw std::runtime_error("pointer viewport boundary "+std::to_string(checks));};
 // A movie leaves the CPU snapshot at 480x272; GPU title lists restore
 // 960x544 without touching that snapshot. Exercise the actual dispatch.
 screen_width=480;screen_height=272;viewport_width=960;viewport_height=544;
 for(int type:{SDL_EVENT_FINGER_DOWN,SDL_EVENT_PEN_DOWN,SDL_EVENT_MOUSE_BUTTON_DOWN}){
  for(auto point:std::vector<std::vector<float>>{{440,400},{959.5f,543.5f},{-1,100},{960,100},{100,544}}){
   direct_pointer.cancel();buttons=held=0;
   auto next=event(type);next.tfinger={point[0],point[1],10,1,1};
   next.ptouch={point[0],point[1],7,1};next.button={point[0],point[1],SDL_BUTTON_LEFT,0};
   queue={next};process();
   const bool inside=point[0]>=0&&point[1]>=0&&point[0]<960&&point[1]<544;
   check(((buttons&1)!=0)==inside);
   if(inside)check(x==point[0]&&y==point[1]);
  }
 }
 // Also reject outside the current smaller viewport even when the CPU
 // snapshot is larger, and honor explicit disabled logical presentation.
 screen_width=960;screen_height=544;viewport_width=480;viewport_height=272;
 buttons=held=0;auto click=event(SDL_EVENT_MOUSE_BUTTON_DOWN);
 click.button={440,400,SDL_BUTTON_LEFT,0};queue={click};process();check(buttons==0);
 viewport_mode=SDL_LOGICAL_PRESENTATION_DISABLED;
 click.button={3000,2000,SDL_BUTTON_LEFT,0};queue={click};process();check(buttons==1);
 viewport_mode=-1;viewport_width=screen_width=1280;viewport_height=screen_height=720;
 direct_pointer.cancel();buttons=held=0;
 return checks;
}
int main(){
 queue={event(SDL_EVENT_KEY_DOWN,SDLK_LCTRL)};process();
 assert(key_down[17]&&pressed.size()==1);
 queue={event(SDL_EVENT_WILL_ENTER_BACKGROUND)};process();
 assert(paused&&key_down.empty()&&pressed.empty()&&buttons==0&&held==0);
 auto click=event(SDL_EVENT_MOUSE_BUTTON_DOWN);click.button.button=SDL_BUTTON_RIGHT;
 queue={event(SDL_EVENT_KEY_DOWN,SDLK_LCTRL),click};process();
 assert(key_down.empty()&&pressed.empty()&&buttons==0&&held==0);
 queue={event(SDL_EVENT_DID_ENTER_FOREGROUND)};process();
 assert(!paused&&key_down.empty());
 queue={event(SDL_EVENT_KEY_DOWN,SDLK_LCTRL)};process();
 assert(key_down[17]&&pressed.size()==1);
 queue={event(SDL_EVENT_WINDOW_FOCUS_LOST)};process();
 assert(key_down.empty()&&pressed.empty()&&buttons==0&&held==0);
 queue={event(SDL_EVENT_WINDOW_FOCUS_GAINED)};process();
 queue={event(SDL_EVENT_KEY_DOWN,SDLK_PAGEUP),event(SDL_EVENT_KEY_DOWN,SDLK_PAGEDOWN)};process();
 assert(pressed==std::vector<int>({33,34}));
 pressed.clear();
 queue={event(SDL_EVENT_KEY_DOWN,SDLK_LCTRL),event(SDL_EVENT_KEY_DOWN,SDLK_RCTRL),
        event(SDL_EVENT_KEY_UP,SDLK_LCTRL)};process();
 assert(key_down[17]&&pressed==std::vector<int>{17});
 queue={event(SDL_EVENT_KEY_UP,SDLK_RCTRL)};process();assert(!key_down[17]);
 pressed.clear();
 auto wheel=event(SDL_EVENT_MOUSE_WHEEL);wheel.wheel.y=1;
 queue={wheel};process();assert(pressed==std::vector<int>{33});
 pressed.clear();wheel.wheel.direction=SDL_MOUSEWHEEL_FLIPPED;
 queue={wheel};process();assert(pressed==std::vector<int>{34});
 pressed.clear();wheel.wheel.y=0;queue={wheel};process();assert(pressed.empty());
 auto middle=event(SDL_EVENT_MOUSE_BUTTON_DOWN);middle.button.button=-123;
 buttons=held=0;queue={middle};process();assert(buttons==0&&held==0);
 middle.button.button=SDL_BUTTON_MIDDLE;
 queue={middle};process();assert(buttons==4&&held==4);
 buttons=0;middle.type=SDL_EVENT_MOUSE_BUTTON_UP;
 queue={middle};process();assert(buttons==0&&held==0);
 int checks=15;
 const int mapped[][2]={{SDLK_RETURN,13},{SDLK_ESCAPE,27},
  {SDLK_LEFT,37},{SDLK_UP,38},{SDLK_RIGHT,39},{SDLK_DOWN,40},{SDLK_PAGEUP,33},{SDLK_PAGEDOWN,34},
  {SDLK_SPACE,32},{SDLK_BACKSPACE,8},{SDLK_TAB,9},{SDLK_LCTRL,17},{SDLK_RCTRL,17},
  {SDLK_LSHIFT,16},{SDLK_RSHIFT,16},{SDLK_LALT,18},{SDLK_RALT,18},{SDLK_CAPSLOCK,20},
  {'a','A'},{'z','Z'},{'0','0'},{'9','9'}};
 for(const auto& pair:mapped){
  key_down.clear();physical_keys.clear();pressed.clear();
  queue={event(SDL_EVENT_KEY_DOWN,pair[0]),event(SDL_EVENT_KEY_DOWN,pair[0])};process();
  assert(pressed==std::vector<int>{pair[1]}&&key_down[pair[1]]);++checks;
  pressed.clear();queue={event(SDL_EVENT_KEY_UP,pair[0])};process();
  assert(pressed.empty()&&!key_down[pair[1]]&&physical_keys.empty());++checks;
 }
 for(int index=0;index<8;++index){
  pressed.clear();key_down.clear();physical_keys.clear();virtual_process(1<<index);
  auto touch_pressed=pressed;
  assert(key_down.empty()&&physical_keys.empty());++checks;
  pressed.clear();
  queue={event(SDL_EVENT_KEY_DOWN,mapped[index][0]),event(SDL_EVENT_KEY_UP,mapped[index][0])};process();
  assert(pressed==touch_pressed&&!key_down[mapped[index][1]]);++checks;
 }
 for(const auto& pair:std::vector<std::vector<int>>{{SDLK_LCTRL,SDLK_RCTRL,17},
       {SDLK_LSHIFT,SDLK_RSHIFT,16},{SDLK_LALT,SDLK_RALT,18}}){
  key_down.clear();physical_keys.clear();pressed.clear();
  queue={event(SDL_EVENT_KEY_DOWN,pair[0]),event(SDL_EVENT_KEY_DOWN,pair[1]),
         event(SDL_EVENT_KEY_UP,pair[0])};process();
  assert(key_down[pair[2]]&&pressed==std::vector<int>{pair[2]});++checks;
  pressed.clear();queue={event(SDL_EVENT_KEY_UP,pair[1])};process();
  assert(!key_down[pair[2]]&&pressed.empty());++checks;
 }
 for(int type:{SDL_EVENT_WINDOW_FOCUS_LOST,SDL_EVENT_WILL_ENTER_BACKGROUND}){
  key_down.clear();physical_keys.clear();pressed.clear();
  queue={event(SDL_EVENT_KEY_DOWN,SDLK_LCTRL),event(SDL_EVENT_KEY_DOWN,SDLK_LSHIFT),
         event(SDL_EVENT_KEY_DOWN,SDLK_SPACE),event(type)};process();
  assert(key_down.empty()&&physical_keys.empty()&&pressed.empty()&&held==0);++checks;
  queue={event(SDL_EVENT_DID_ENTER_FOREGROUND)};process();
 }
 const int recovery_checks=lifecycle_checks();checks+=recovery_checks;
 const int viewport_checks=pointer_viewport_checks();checks+=viewport_checks;
 std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<",\"lifecycle_boundary_checks\":"<<recovery_checks<<",\"pointer_viewport_checks\":"<<viewport_checks<<"}";
}
"""
    definitions = "\n".join(f"constexpr int {name}={1000+i};" for i, name in enumerate(constants))
    folder = archive_dir("sdl_input")
    target = folder/"20261111_sdl_input.cpp"
    target.write_text(stub.replace("// CONSTANTS", definitions).replace("// LOOP", block)
                      .replace("// TOUCH KEYS", virtual_block), encoding="utf8")
    env = msvc_environment()
    executable = folder/"20261111_sdl_input.exe"
    compiler=Path(env["VCTOOLSINSTALLDIR"])/"bin/Hostx64/x64/cl.exe"
    command = [str(compiler), "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I"+str(ROOT/"player/android"), str(target),
               "/Fe:"+str(executable), "/Fo:"+str(folder/"20261111_sdl_input.obj")]
    try:
        result = subprocess.run(command, cwd=folder, env=env, capture_output=True, timeout=60)
        (folder/"20261111_compile.txt").write_bytes(result.stdout+result.stderr)
        assert result.returncode == 0, result.stdout.decode("utf8", errors="replace")
        result = subprocess.run([str(executable)], capture_output=True, timeout=15)
        (folder/"20261111_run.txt").write_bytes(result.stdout+result.stderr)
        assert result.returncode == 0, result.stderr.decode("utf8", errors="replace")
        report = json.loads(result.stdout)
    finally:
        for pattern in ("*.exe", "*.obj", "*.pdb", "*.ilk"):
            for path in folder.glob(pattern):
                assert path.resolve().is_relative_to(folder.resolve())
                path.unlink()
    report["original_wheel"]=({"status":"not_run","reason":"explicit --host-only"}
                              if host_only else original_wheel())
    assert sha256(source) == source_hash, "production host changed during verification"
    report.update(timestamp=timestamp(), source_sha256=source_hash, device_accessed=False,
                  evidence=str(folder.relative_to(ROOT)), test_sha256=sha256(Path(__file__)),
                  build_artifacts_removed=True,
                  scope="unchanged production SDL event dispatch block, deterministic input and observed reset/reupload boundaries",
                  limits="GL context/resource retirement is covered by test_render_pipeline_recovery.py; actual Android lifecycle remains device verification")
    write_json(folder/"20261111_result.json", report)
    write_json(ROOT/"reports/emulator_sdl_input_tests.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host-only",action="store_true",help="Only host SDL dispatch; do not load the separate original EXE wheel oracle")
    run(parser.parse_args().host_only)
