"""Verify retained production scenes across movie fallback, reset and host handoff."""
from __future__ import annotations

import json
from pathlib import Path
import re
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, archive_dir, sha256, timestamp, write_json


# A small, independent SDL emulator retains both the back buffer and the last
# successful swap. Failed rendering cannot accidentally pass by drawing black
# or by retaining a previous successful texture upload.
FAKE_SDL = r'''
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
using Uint32=uint32_t;
constexpr Uint32 SDL_EVENT_RENDER_DEVICE_RESET=0x2001,SDL_EVENT_RENDER_TARGETS_RESET=0x2000;
constexpr Uint32 SDL_EVENT_DID_ENTER_FOREGROUND=0x106;
constexpr int SDL_PIXELFORMAT_RGBA32=1,SDL_TEXTUREACCESS_STREAMING=1,SDL_SCALEMODE_LINEAR=1;
constexpr int SDL_TEXTUREACCESS_STATIC=2,SDL_SCALEMODE_NEAREST=2,SDL_BLENDMODE_NONE=0,SDL_BLENDMODE_BLEND=1;
struct SDL_FRect{float x,y,w,h;};
struct SDL_Rect{int x,y,w,h;};
struct SDL_Texture{int w,h,blend=0;std::vector<uint8_t> pixels;};
struct SDL_Renderer{
 int w=4,h=3;uint8_t color[4]{0,0,0,255};
 std::vector<uint8_t> back=std::vector<uint8_t>(48),visible=back;
};
namespace fake{
 enum Failure{NONE,CREATE,SCALE,UPDATE,COLOR,CLEAR,DRAW,PRESENT};
 inline Failure failure=NONE;
 inline int allocations=0,destroyed=0,presents=0,draws=0;
 inline uint64_t clock_ns=0;
 inline std::string error;
 inline bool fail(Failure point){if(failure!=point)return false;failure=NONE;error="injected failure";return true;}
}
inline const char* SDL_GetError(){return fake::error.c_str();}
inline SDL_Texture* SDL_CreateTexture(SDL_Renderer*,int,int,int w,int h){
 if(fake::fail(fake::CREATE))return nullptr;
 ++fake::allocations;return new SDL_Texture{w,h,0,std::vector<uint8_t>(size_t(w)*h*4)};
}
inline void SDL_DestroyTexture(SDL_Texture* t){if(t){++fake::destroyed;delete t;}}
inline bool SDL_SetTextureScaleMode(SDL_Texture*,int){return !fake::fail(fake::SCALE);}
inline bool SDL_SetTextureBlendMode(SDL_Texture* t,int mode){t->blend=mode;return true;}
inline bool SDL_UpdateTexture(SDL_Texture* t,const SDL_Rect* rect,const void* data,int pitch){
 if(fake::fail(fake::UPDATE))return false;
 const SDL_Rect r=rect?*rect:SDL_Rect{0,0,t->w,t->h};
 if(r.x<0||r.y<0||r.w<=0||r.h<=0||r.x+r.w>t->w||r.y+r.h>t->h||pitch<t->w*4)return false;
 auto bytes=static_cast<const uint8_t*>(data);
 for(int y=0;y<r.h;++y)std::memcpy(t->pixels.data()+(size_t(r.y+y)*t->w+r.x)*4,
                                  bytes+size_t(y)*pitch,size_t(r.w)*4);
 return true;
}
inline bool SDL_SetRenderDrawColor(SDL_Renderer* r,int a,int b,int c,int d){
 if(fake::fail(fake::COLOR))return false;
 r->color[0]=uint8_t(a);r->color[1]=uint8_t(b);r->color[2]=uint8_t(c);r->color[3]=uint8_t(d);return true;
}
inline bool SDL_RenderClear(SDL_Renderer* r){
 if(fake::fail(fake::CLEAR))return false;
 for(size_t at=0;at<r->back.size();at+=4)std::memcpy(r->back.data()+at,r->color,4);
 return true;
}
inline bool SDL_RenderTexture(SDL_Renderer* r,SDL_Texture* t,const SDL_FRect* source,const SDL_FRect* destination){
 if(fake::fail(fake::DRAW))return false;
 if(!t){fake::error="null texture";return false;}
 const SDL_FRect s=source?*source:SDL_FRect{0,0,float(t->w),float(t->h)};
 const SDL_FRect d=destination?*destination:SDL_FRect{0,0,float(r->w),float(r->h)};
 for(int y=0;y<r->h;++y)for(int x=0;x<r->w;++x){
  if(x+0.5f<d.x||y+0.5f<d.y||x+0.5f>=d.x+d.w||y+0.5f>=d.y+d.h)continue;
  const int sx=int(std::floor(s.x+(x+0.5f-d.x)*s.w/d.w));
  const int sy=int(std::floor(s.y+(y+0.5f-d.y)*s.h/d.h));
  if(sx<0||sy<0||sx>=t->w||sy>=t->h)return false;
  const auto* from=t->pixels.data()+(size_t(sy)*t->w+sx)*4;
  auto* to=r->back.data()+(size_t(y)*r->w+x)*4;
  if(t->blend&&from[3]!=255){
   for(int c=0;c<3;++c)to[c]=uint8_t((unsigned(from[c])*from[3]+unsigned(to[c])*(255-from[3]))/255);
   to[3]=uint8_t(from[3]+unsigned(to[3])*(255-from[3])/255);
  }else std::memcpy(to,from,4);
 }
 ++fake::draws;return true;
}
inline uint64_t SDL_GetTicksNS(){return fake::clock_ns;}
inline bool SDL_RenderPresent(SDL_Renderer* r){
 fake::clock_ns+=170000;
 if(fake::fail(fake::PRESENT))return false;
 r->visible=r->back;++fake::presents;return true;
}
'''


CHECKS = r'''
#include "render_recovery.hpp"
#include "ordered_presenter.hpp"
#include <iostream>
using namespace majiro::android_host;
int checks=0;
void require(bool ok,const char* message){++checks;if(!ok)throw std::runtime_error(message);}
uint64_t hash(const std::vector<uint8_t>& bytes){
 uint64_t value=14695981039346656037ull;for(auto b:bytes){value^=b;value*=1099511628211ull;}return value;
}
std::vector<uint8_t> scene(int variant){
 std::vector<uint8_t> result;
 for(int y=0;y<3;++y)for(int x=0;x<4;++x){
  result.push_back(uint8_t(25+variant*31+x*23));result.push_back(uint8_t(30+y*39));
  result.push_back(uint8_t(80+variant*17));result.push_back(255);
 }return result;
}
majiro::render::DisplayList make_list(int variant){
 using namespace majiro::render;
 auto data=std::make_shared<const std::vector<uint8_t>>(scene(variant));
 Draw draw;draw.texture={uint64_t(variant+1),4,3,data};draw.kind=Draw::copy;draw.blend=false;
 draw.sw=draw.w=4;draw.sh=draw.h=3;unit_rectangle(draw,4,3,0,0,4,3,0,0);
 return {4,3,0,uint64_t(variant+1),{draw}};
}
std::vector<uint8_t> overlay(std::vector<uint8_t> expected,int x,int y){
 const uint8_t video[]={201,14,39,255,72,200,53,255};
 for(int i=0;i<2;++i)for(int c=0;c<4;++c)expected[(size_t(y)*4+x+i)*4+c]=video[i*4+c];
 return expected;
}
std::vector<uint8_t> black(){std::vector<uint8_t> result(48);for(size_t i=3;i<48;i+=4)result[i]=255;return result;}
int main(){try{
 SDL_Renderer renderer;Presentation p;
 const std::vector<uint8_t> stale(48,7),video{201,14,39,255,72,200,53,255};
 const FrameView obsolete{4,3,&stale},movie{2,1,&video};
 const SDL_FRect rect{1,1,2,1},moved{0,2,2,1};
 {
  TextureCache screen;
  const auto previous=scene(0);
  auto next=previous;
  screen.consumed();
  require(!screen.changed_frame(4,3,previous,next)&&!screen.dirty(),"identical CPU client marked dirty");
  next.back()^=1;
  require(screen.changed_frame(4,3,previous,next)&&screen.dirty(),"last alpha byte ignored");
  require(!screen.changed_frame(4,3,next,next)&&screen.dirty(),"duplicate lost pending refresh");
  std::string error;
  require(screen.upload(&renderer,4,3,next,"screen",error),"first fallback upload failed");
  require(screen.get()->pixels==next,"fallback upload missed alpha change");
  screen.changed();next.front()^=19;
  require(screen.changed_frame(4,3,previous,next),"full invalidation skipped updated pixels");
  require(screen.upload(&renderer,4,3,next,"screen",error)&&screen.get()->pixels==next,"full refresh incomplete");
  screen.clear();
 }
 auto list=make_list(0);const auto original=scene(0);
 require(p.submit_list(&renderer,list),"initial retained GPU list draws");
 require(list.draws.size()==1&&list.draws.front().texture.rgba==p.retained_list().draws.front().texture.rgba,
         "borrowed list lost its original texture");
 require(renderer.visible==original,"GPU scene equals independent reference pixels");
 const auto scene_hash=hash(renderer.visible);
 // Host movie(play) invalidates layout, while the screen CPU buffer may still
 // contain an older scene from before the GPU backend was selected.
 p.redraw();
 require(p.draw(&renderer,obsolete,movie,true,true,rect),"GPU scene to CPU movie fallback succeeds");
 require(renderer.visible==overlay(original,1,1),"CPU movie retains the exact latest GPU background");
 const auto movie_hash=hash(renderer.visible);
 auto presented=p.presented;
 require(p.draw(&renderer,obsolete,movie,true,true,rect)&&p.presented==presented,
         "unchanged movie frame does not redundantly swap");
 p.redraw();require(p.draw(&renderer,obsolete,movie,true,true,moved),"movie rectangle change redraws");
 require(renderer.visible==overlay(original,0,2),"moving movie removes its old rectangle");
 p.redraw();require(p.draw(&renderer,obsolete,movie,false,true,rect),"clear-background movie draws");
 require(renderer.visible==overlay(black(),1,1),"movie clear mode blacks only the surrounding scene");
 p.redraw();require(p.draw(&renderer,obsolete,{},true,false,rect),"movie stop restores scene");
 require(renderer.visible==original,"movie stop leaves no stale overlay or black background");
 for(auto event:{SDL_EVENT_RENDER_DEVICE_RESET,SDL_EVENT_RENDER_TARGETS_RESET,SDL_EVENT_DID_ENTER_FOREGROUND}){
  require(p.event(event),"production reset accepted");
  require(p.draw(&renderer,obsolete,{},true,false,rect),"retained GPU scene survives reset");
  require(renderer.visible==original,"reset recovers exact GPU source pixels without a live CPU page");
  p.redraw();require(p.draw(&renderer,obsolete,movie,true,true,rect),"movie resumes after scene reset");
  require(p.event(event),"movie reset accepted");
  require(p.draw(&renderer,obsolete,movie,true,true,rect),"same-sequence movie reuploads after reset");
  require(renderer.visible==overlay(original,1,1),"movie and retained background restored after reset");
 }
 require(p.device_resets==2&&p.target_resets==2&&p.foregrounds==2,"reset types counted independently");
 // A new immutable list must discard the prior materialized CPU background.
 list=make_list(1);p.retain_list(list);p.fallback_list();
 require(p.draw(&renderer,obsolete,movie,true,true,rect),"new scene during CPU movie fallback draws");
 require(renderer.visible==overlay(scene(1),1,1),"latest accepted list replaces the cached background");
 for(auto point:{fake::CREATE,fake::SCALE,fake::UPDATE,fake::COLOR,fake::CLEAR,fake::DRAW,fake::PRESENT}){
  Presentation recovery;SDL_Renderer target;const auto wanted=make_list(2);
  auto before=fake::presents;fake::failure=point;
  require(!recovery.submit_list(&target,wanted),"injected GPU submit failure is reported");
  require(recovery.failures==1&&fake::presents==before,"failed GPU frame never reports a successful swap");
  require(recovery.draw(&target,obsolete,{},true,false,rect),"failed GPU submission falls back to CPU");
  require(target.visible==scene(2),"CPU fallback draws the accepted failed GPU frame rather than old CPU bytes");
  recovery.clear();
 }
 for(auto point:{fake::CREATE,fake::SCALE,fake::UPDATE,fake::COLOR,fake::CLEAR,fake::DRAW,fake::PRESENT}){
  Presentation recovery;SDL_Renderer target;recovery.retain_list(make_list(3));recovery.fallback_list();
  auto before=fake::presents;fake::failure=point;
  require(!recovery.draw(&target,obsolete,movie,true,true,rect),"injected CPU movie failure is reported");
  require(fake::presents==before,"partial CPU movie frame is never swapped");
  require(recovery.draw(&target,obsolete,movie,true,true,rect),"CPU movie retry recovers retained data");
  require(target.visible==overlay(scene(3),1,1),"CPU movie retry restores the whole scene and overlay");
  recovery.clear();
 }
 // Exercise the real one-frame mailbox, including acknowledgement timing and
 // cancellation of receipts when a frame draw fails.
 majiro::render::OrderedPresenter mailbox;std::vector<int> order;int state=1;
 mailbox.submit([&]{order.push_back(state);});mailbox.acknowledge([&]{order.push_back(10);});
 require(order.empty(),"staged presentation and receipt remain pending");
 mailbox.drain();state=2;order.push_back(20);
 require(order==std::vector<int>({1,10,20}),"host state changes follow the preceding draw and receipt");
 mailbox.submit([&]{order.push_back(2);});
 mailbox.submit([&]{order.push_back(3);});
 require(order.back()==2&&mailbox.backpressure==1,"backpressure preserves the older frame");
 mailbox.drain();require(order.back()==3,"newer frame follows older frame");
 bool acknowledged=false;
 mailbox.submit([]{throw std::runtime_error("draw failure");});mailbox.acknowledge([&]{acknowledged=true;});
 try{mailbox.drain();require(false,"failed draw unexpectedly succeeded");}catch(const std::runtime_error&){}
 require(!acknowledged&&!mailbox.pending(),"failed draw does not acknowledge its receipt");
 // A pending frame supersedes the retained image when the window returns.
 // Multiple receipts must observe the new image before another swap.
 for(auto event:{SDL_EVENT_RENDER_DEVICE_RESET,SDL_EVENT_RENDER_TARGETS_RESET,SDL_EVENT_DID_ENTER_FOREGROUND}){
  mailbox.clear();
  Presentation resume;SDL_Renderer window;
  require(resume.submit_list(&window,make_list(4)),"establish pre-suspend scene");
  const auto before=fake::presents;
  int receipts=0;
  mailbox.submit_latest([&]{require(false,"replaced frame reached restored window");});
  const auto receipt=[&]{
   require(window.visible==scene(6)&&fake::presents==before+1,"receipt before new output");
   ++receipts;
  };
  mailbox.acknowledge(receipt);
  mailbox.submit_latest([&]{require(resume.submit_list(&window,make_list(6)),"pending scene restore");});
  mailbox.acknowledge(receipt);
  require(resume.event(event)&&resume.needs_redraw()&&receipts==0,"invalidated output acknowledged early");
  if(resume.needs_redraw())mailbox.drain();
  require(resume.draw(&window,obsolete,{},true,false,rect),"post-recovery layout");
  require(receipts==2&&fake::presents==before+1&&!resume.needs_redraw(),"restoration replayed stale scene");
  resume.redraw();
  require(resume.needs_redraw()&&resume.draw(&window,obsolete,{},true,false,rect),"window exposure redraw");
  require(fake::presents==before+2&&window.visible==scene(6),"exposure altered scene");
  resume.clear();
 }
 p.clear();require(fake::allocations==fake::destroyed,"all production caches release textures");
 std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks
  <<",\"gpu_failures_injected\":7,\"cpu_movie_failures_injected\":7,\"reset_transitions\":6"
  <<",\"scene_fnv1a64\":\""<<std::hex<<scene_hash<<"\",\"movie_fnv1a64\":\""<<movie_hash<<"\"}";
 return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<"\n";return 1;}}
'''


def function(text: str, signature: str) -> str:
    start = text.index(signature)
    opening = text.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def host_contracts() -> list[str]:
    text = (ROOT / "player/android/game_host.cpp").read_text(encoding="utf8")
    names: list[str] = []

    def check(ok: bool, label: str):
        assert ok, "render pipeline wiring: " + label
        names.append(label)

    check(bool(re.search(r"std::atomic<bool>\s+movie_shared_surface", text)), "shared movie state is atomic")
    check("HOST(render_backend)" in text and "PRODUCER(render_backend)" not in text,
          "render backend changes execute on the owner")
    guard = function(text, "int guarded(lua_State* state)")
    check(guard.index("frame_presenter.drain()") < guard.index("lua_pcall("),
          "queued frames drain before protected owner callbacks mutate host state")
    suspend = text[text.index("else if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND)"):
                   text.index("else if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND)")]
    check(suspend.index("render_paused=true") < suspend.index("PLAYER_SUSPEND") and
          guard.count("if(!render_paused)frame_presenter.drain()") == 2,
          "suspend storage callbacks preserve the mailbox while the surface is unavailable")
    check("if(display_ready||presentation.needs_redraw())frame_presenter.drain()" in text,
          "window recovery consumes the staged frame before replaying the previous client")
    check("if(!was_paused)frame_publication.trim_idle()" in text,
          "only idle CPU frame slots are trimmed on entering background")
    schedule = function(text, "void schedule_presentation(")
    check("logic_executor->is_owner()" in schedule and "frame_presenter.drain();draw();return;" in schedule,
          "explicit PSP owner presentation draws synchronously")
    check("logic_executor->post(std::move(publish))" in schedule and "frame_presenter.submit" in schedule,
          "worker publication uses the bounded owner queue and ordered mailbox")
    install = function(text, "void install_pixels()")
    cpu = install[install.index("auto publish_frame="):install.index("callbacks.present_frame=")]
    check(cpu.index("presentation.screen.changed_frame") < cpu.index("screen_buffer.emplace") <
          cpu.index("if(!changed&&!client_resized)") < cpu.index("presentation.software()"),
          "pixel equality is evaluated against the old lease before adopting an identical shared client")
    check("presentation.needs_redraw()" in cpu[:cpu.index("presentation.software()")],
          "identical CPU pixels respect pending window redraws")
    gpu = install[install.index("callbacks.display_list="):install.index("callbacks.png =")]
    check("presentation.retain_list(std::move(snapshot))" in gpu and
          "presentation.submit_list(renderer,std::move(snapshot)" in gpu and "presentation.fallback_list()" in gpu,
          "accepted immutable GPU lists survive submit failures")
    check("const auto& scene=presentation.retained_list()" in gpu and
          "majiro::render::materialize(scene)" in gpu and "refresh_movie_frame(true)" in gpu,
          "shared video failure restores the accepted scene and requests CPU movie pixels")
    check("pixels::command(" not in gpu and "force_cpu_backend=true" in gpu,
          "parallel GPU recovery does not mutate live portable pages")
    boundary = text[text.index("if(force_cpu_backend)"):text.index('lua_getglobal(lua, "PLAYER_TICK")')]
    check("majiro::pixels::display_lists(false)" in boundary,
          "GPU provider fallback is applied before the next logic tick")
    movie = function(text, "int movie(lua_State* state)")
    check(movie.count("presentation.redraw()") >= 3,
          "movie play stop and completion invalidate layout")
    shared = function(text, "bool draw_shared_movie()")
    check("if(!frame)" in shared and "resident.draw_shared(renderer,0" in re.sub(r"\s+", "", shared),
          "shared playback before its first decoded frame still publishes the current scene")
    psp = (ROOT / "player/android/psp_display.hpp").read_text(encoding="utf8")
    check("presentation.redraw()" in psp and "HOST(psp_display)" in text,
          "PSP ownership changes remain serialized and invalidate retained layout")
    return names


def run():
    folder = archive_dir("render_pipeline_recovery")
    production = [ROOT / path for path in ("player/android/render_recovery.hpp", "player/android/gpu_display.hpp",
        "player/core/display_list.hpp", "player/core/ordered_presenter.hpp", "player/android/game_host.cpp",
        "player/android/psp_display.hpp", "player/android/gles3_display.hpp")]
    hashes = {str(path.relative_to(ROOT)): sha256(path) for path in production}
    contracts = host_contracts()
    include = folder / "include/SDL3"
    include.mkdir(parents=True)
    (include / "SDL.h").write_text(FAKE_SDL, encoding="ascii")
    source = folder / "render_pipeline_recovery.cpp"
    source.write_text(CHECKS, encoding="ascii")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    executable = folder / "render_pipeline_recovery.exe"
    command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8", "/MT",
               "/I" + str(folder / "include"), "/I" + str(ROOT / "player/android"),
               "/I" + str(ROOT / "player/core"), str(source),
               "/Fo" + str(folder / "render_pipeline_recovery.obj"), "/Fe" + str(executable)]
    try:
        for label, args in (("compile", command), ("run", [str(executable)])):
            result = subprocess.run(args, cwd=folder, env=environment, capture_output=True, timeout=120)
            (folder / (label + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(label + " failed: " + str(folder / (label + ".log")))
        report = json.loads(result.stdout)
    finally:
        for pattern in ("*.exe", "*.obj", "*.pdb", "*.ilk"):
            for path in folder.glob(pattern):
                assert path.resolve().is_relative_to(folder.resolve())
                path.unlink()
    assert hashes == {str(path.relative_to(ROOT)): sha256(path) for path in production}, "production sources changed during verification"
    report.update(timestamp=timestamp(), device_accessed=False, source_sha256=hashes,
                  host_contracts=contracts, evidence=str(folder.relative_to(ROOT)),
                  test_sha256=sha256(Path(__file__)),
                  scope="production Presentation, SDL reference ResidentDisplay and OrderedPresenter with independent framebuffer emulation",
                  limits="Desktop injected failure tests; Android GLES context, external video textures and surface scanout require device verification.",
                  build_artifacts_removed=True)
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/render_pipeline_recovery.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return report


if __name__ == "__main__":
    run()
