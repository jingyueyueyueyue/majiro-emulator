"""Execute real EGL/GLES with the production presentation owner and SDL oracle."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, timestamp, write_json
from test_render_pipeline_recovery import FAKE_SDL
from gles_test_support import ANGLE, import_libraries, include_headers

CHECKS = r'''
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <vector>
#include <iostream>
#include <array>
static uint64_t native_swaps=0;
static bool fail_swap=false;
static std::vector<uint8_t> native_visible;
static EGLBoolean counted_swap(EGLDisplay d,EGLSurface s){
 if(fail_swap){fail_swap=false;return EGL_FALSE;}
 GLint w=0,h=0;eglQuerySurface(d,s,EGL_WIDTH,&w);eglQuerySurface(d,s,EGL_HEIGHT,&h);
 std::vector<uint8_t> pixels(size_t(w)*h*4);glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
 native_visible.resize(pixels.size());for(int y=0;y<h;++y)std::copy_n(pixels.data()+size_t(h-y-1)*w*4,size_t(w)*4,native_visible.data()+size_t(y)*w*4);
 ++native_swaps;return eglSwapBuffers(d,s);
}
#define eglSwapBuffers counted_swap
#include "render_recovery.hpp"
#undef eglSwapBuffers
using namespace majiro::android_host;
using namespace majiro::render;
static int assertions=0;
void check(bool ok,const char* message){++assertions;if(!ok)throw std::runtime_error(message);}
std::vector<uint8_t> scene(int n){std::vector<uint8_t> bytes;for(int y=0;y<3;++y)for(int x=0;x<4;++x){
 bytes.push_back(uint8_t(n*13+x*31));bytes.push_back(uint8_t(n*3+y*67));bytes.push_back(uint8_t(n*7+x*11+y*17));bytes.push_back(255);}return bytes;}
DisplayList list(int n,const std::vector<uint8_t>& bytes){Draw draw;draw.kind=Draw::copy;
 draw.texture={uint64_t(n+10),4,3,std::make_shared<const std::vector<uint8_t>>(bytes)};unit_rectangle(draw,4,3,0,0,4,3,0,0);
 return {4,3,0,uint64_t(n+10),{draw}};}
#if TEST_AFTER
void movie_coordinate_checks(SDL_Renderer& renderer){
 // Current SDL client units are independent of the last CPU/GPU texture.
 // A 4x3 output models native 480x272 versus a retained double-size scene.
 Gles3Display display;std::string error;GLuint texture=0;
 const std::vector<uint8_t> solid(8*6*4,255),cpu_scene(4*3*4,255);
 check(display.scene_frame(&renderer,8,6,solid,1,error),"retain double-size GPU scene");
 check(display.with_context([&]{
  glGenTextures(1,&texture);glBindTexture(GL_TEXTURE_2D,texture);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
  const uint8_t white[]={255,255,255,255};glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,white);return true;
 },error),"create shared movie test texture");
 const std::vector<uint8_t> white{255,255,255,255};
 auto expected=[&](int left,int top,int width,int height){
  std::vector<uint8_t> result(4*3*4,0);for(size_t n=3;n<result.size();n+=4)result[n]=255;
  for(int y=top;y<top+height;++y)for(int x=left;x<left+width;++x)
   std::fill_n(result.data()+(y*4+x)*4,4,255);
  return result;
 };
 for(bool disabled:{false,true})for(int scale:{1,2}){
  fake::logical_width=4*scale;fake::logical_height=3*scale;
  fake::logical_mode=disabled?SDL_LOGICAL_PRESENTATION_DISABLED:SDL_LOGICAL_PRESENTATION_LETTERBOX;
  const int unit=disabled?1:scale;
  SDL_FRect full{0,0,float(4*unit),float(3*unit)},part{float(unit),float(unit),float(2*unit),float(unit)};
  check(display.draw_shared(&renderer,texture,1,1,full,false,error),"shared movie after mismatched GPU scene");
  check(native_visible==expected(0,0,4,3),"shared movie fills current client without half-size output");
  check(display.draw_shared(&renderer,texture,1,1,part,false,error),"shared movie offset rectangle");
  check(native_visible==expected(1,1,2,1),"shared movie offsets use current client units");
  check(display.draw_cpu(&renderer,4,3,nullptr,2,&white,1,1,full,error),"CPU movie after mismatched CPU scene");
  check(native_visible==expected(0,0,4,3),"CPU movie fills current client without double-size output");
  check(display.draw_cpu(&renderer,4,3,nullptr,2,&white,1,1,part,error),"CPU movie offset rectangle");
  check(native_visible==expected(1,1,2,1),"CPU movie offsets use current client units");
 }
 fake::logical_width=4;fake::logical_height=1;fake::logical_rect={0,1,4,1};
 fake::logical_mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;
 check(display.draw_shared(&renderer,texture,1,1,{1,0,2,1},false,error),"letterboxed shared movie");
 check(native_visible==expected(1,1,2,1),"shared movie respects nonzero letterbox offset");
 check(display.draw_cpu(&renderer,8,6,nullptr,4,&white,1,1,{1,0,2,1},error),"letterboxed CPU movie");
 check(native_visible==expected(1,1,2,1),"CPU movie respects nonzero letterbox offset");
 fake::logical_width=8;fake::logical_height=6;fake::logical_rect={0,0,4,3};
 fake::logical_mode=SDL_LOGICAL_PRESENTATION_STRETCH;
 check(display.draw_shared(&renderer,texture,1,1,{0,0,8,6},false,error),"stretched shared movie");
 check(native_visible==expected(0,0,4,3),"shared movie preserves stretch viewport policy");
 check(display.draw_cpu(&renderer,4,3,nullptr,5,&white,1,1,{0,0,8,6},error),"stretched CPU movie");
 check(native_visible==expected(0,0,4,3),"CPU movie preserves stretch viewport policy");
 check(display.with_context([&]{glDeleteTextures(1,&texture);return true;},error),"release coordinate test texture");
 display.invalidate();
 // Each presenter captures the current EGL context as its SDL restore target.
 // Finish the first owner before creating the no-prior-scene fixture.
 Gles3Display empty;
 fake::logical_width=4;fake::logical_height=3;fake::logical_mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;
 check(empty.draw_cpu(&renderer,0,0,nullptr,3,&white,1,1,{1,1,2,1},error),"movie without prior CPU scene");
 check(native_visible==expected(1,1,2,1),"no-scene movie does not derive client size from rectangle extent");
 empty.invalidate();
 fake::logical_width=fake::logical_height=0;
 fake::logical_mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;fake::logical_rect={};
}
#endif
int main(){try{
 EGLDisplay egl=eglGetDisplay(EGL_DEFAULT_DISPLAY);EGLint a,b;check(eglInitialize(egl,&a,&b),"eglInitialize");eglBindAPI(EGL_OPENGL_ES_API);
 EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
 EGLConfig config;EGLint count;check(eglChooseConfig(egl,attrs,&config,1,&count)&&count,"eglChooseConfig");
 EGLint ctxattrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};auto ctx=eglCreateContext(egl,config,EGL_NO_CONTEXT,ctxattrs);
 EGLint surfattrs[]={EGL_WIDTH,4,EGL_HEIGHT,3,EGL_NONE};auto surface=eglCreatePbufferSurface(egl,config,surfattrs);
 check(eglMakeCurrent(egl,surface,surface,ctx),"eglMakeCurrent");SDL_Renderer renderer;Presentation p;SDL_FRect rect{1,1,2,2};
 for(int n=0;n<1000;++n){auto bytes=scene(n);const auto old_native=native_swaps;const auto old_sdl=fake::presents;
  if(n%2){check(p.submit_list(&renderer,list(n,bytes)),"GPU list submission");}
  else {p.software();p.screen.changed();p.redraw();check(p.draw(&renderer,{4,3,&bytes},{},true,false,rect),"CPU raster submission");}
  check(native_swaps-old_native+fake::presents-old_sdl==1,"exactly one presentation per changed frame");
  check((native_swaps!=old_native?native_visible:renderer.visible)==bytes,"full CPU/GPU frame RGBA");
 }
 const auto mixed_native=native_swaps;const auto mixed_sdl=fake::presents;
#if TEST_AFTER
 {
  // SDL took back the thread during a retained presentation. Keep the old
  // surface live so a stale restore would succeed and be observable.
  auto replacement=eglCreatePbufferSurface(egl,config,surfattrs);
  check(eglGetCurrentContext()==p.resident.shared_context(),"missing retained presenter");
  check(eglMakeCurrent(egl,replacement,replacement,ctx),"SDL replacement surface");
  std::string error;
  check(!p.resident.with_context([]{return false;},error),"injected presentation failure");
  check(eglGetCurrentContext()==ctx&&eglGetCurrentSurface(EGL_DRAW)==replacement&&
        eglGetCurrentSurface(EGL_READ)==replacement,"restored obsolete SDL surface");
  check(p.resident.with_context([]{return true;},error,true),"retain replacement binding");
  check(eglMakeCurrent(egl,surface,surface,p.resident.shared_context()),"presenter surface rebound");
  check(p.resident.with_context([]{return true;},error)&&eglGetCurrentContext()==ctx&&
        eglGetCurrentSurface(EGL_DRAW)==surface&&eglGetCurrentSurface(EGL_READ)==surface,
        "retained presenter restored the wrong surface");
  check(eglDestroySurface(egl,replacement),"destroy replacement surface");
 }
#endif
 auto bytes=scene(7);const std::vector<uint8_t> video{255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};
 auto expected=bytes;for(int y=0;y<2;++y)for(int x=0;x<2;++x)std::copy_n(video.data()+(y*2+x)*4,4,expected.data()+((y+1)*4+x+1)*4);
 p.software();p.screen.changed();p.movie.changed();p.redraw();auto old_native=native_swaps;
 check(p.draw(&renderer,{4,3,&bytes},{2,2,&video},true,true,rect),"CPU movie fallback submission");
 check((native_swaps!=old_native?native_visible:renderer.visible)==expected,"CPU movie top-down four corner colors");
 uint64_t recovery_native=0,rejected_list_failures=0,repeated_before=0,repeated_after=0;
#if TEST_AFTER
 std::string handoff_error;
 check(p.resident.with_context([]{return true;},handoff_error)&&eglGetCurrentContext()==ctx,
       "mixed presenter did not return ownership to SDL");
 movie_coordinate_checks(renderer);
 check(eglGetCurrentContext()==ctx&&eglGetCurrentSurface(EGL_DRAW)==surface&&eglGetCurrentSurface(EGL_READ)==surface,
       "coordinate fixtures did not restore the SDL binding");
 recovery_probe::verify(renderer);
 {
  Presentation overlay;
  overlay.software();
  check(overlay.draw(&renderer,{4,3,&bytes},{2,2,&video},true,true,rect),"initial CPU scene with video");
  check(native_visible==expected,"initial CPU scene and video bytes");
  auto uploads=overlay.resident.uploads;
  auto changed=bytes;changed[0]^=93;
  auto combined=expected;combined[0]=changed[0];
  overlay.software();overlay.screen.changed();
  check(overlay.draw(&renderer,{4,3,&changed},{2,2,&video},true,true,rect),"scene-only update under video");
  check(native_visible==combined&&overlay.resident.uploads==uploads+1,"scene update reuploaded retained video");
  auto next_video=video;next_video[0]=37;combined[(4+1)*4]=37;
  overlay.movie.changed();
  check(overlay.draw(&renderer,{4,3,&changed},{2,2,&next_video},true,true,rect),"new CPU video frame");
  check(native_visible==combined&&overlay.resident.uploads==uploads+2,"new movie sequence reused old texels");
  check(overlay.event(SDL_EVENT_DID_ENTER_FOREGROUND),"foreground invalidation with active overlay");
  uploads=overlay.resident.uploads;
  check(overlay.draw(&renderer,{4,3,&changed},{2,2,&next_video},true,true,rect),"restore retained CPU overlay");
  check(native_visible==combined&&overlay.resident.uploads==uploads+2,"foreground lost scene or video texture");
  overlay.clear();
 }
 // A layout transition is a changed frame even when the host did not issue
 // an extra redraw notification. A movie receipt cannot stand for a list.
 Presentation transitions;check(transitions.submit_list(&renderer,list(2001,bytes)),"layout initial scene");
 check(transitions.draw(&renderer,{4,3,&bytes},{2,2,&video},true,true,rect),"layout scene to movie");
 check(native_visible==expected,"layout movie RGBA");
 check(transitions.draw(&renderer,{4,3,&bytes},{},true,false,rect),"layout movie to scene");
 check(native_visible==bytes,"stopped movie leaves no retained overlay");
 check(transitions.draw(&renderer,{4,3,&bytes},{2,2,&video},true,true,rect),"repeat scene to same movie layout");
 check(native_visible==expected,"same movie layout restored after list replaced it");
 check(transitions.draw(&renderer,{4,3,&bytes},{},true,false,rect),"repeat movie to scene");
 check(native_visible==bytes,"repeat stopped movie leaves no retained overlay");
 std::string external_error;check(transitions.resident.draw_shared(&renderer,0,1,1,rect,false,external_error),"external shared movie clear swap");
 transitions.external_presented();std::vector<uint8_t> black(48,0);for(size_t at=3;at<black.size();at+=4)black[at]=255;
 check(native_visible==black,"external shared movie actually replaced list pixels");
 check(transitions.draw(&renderer,{4,3,&bytes},{},true,false,rect),"list resumes after external movie swap");
 check(native_visible==bytes,"external shared movie leaves no retained overlay");
 const auto hidden_frames=transitions.resident.frames,hidden_swaps=native_swaps;
 transitions.retain_list(list(2010,scene(10)));
 transitions.retain_list(list(2011,scene(11)));
 check(transitions.resident.frames==hidden_frames&&native_swaps==hidden_swaps,"hidden scene rendered early");
 check(transitions.prepare_shared_scene(&renderer,external_error),"prepare latest scene for clear=0");
 check(transitions.prepare_shared_scene(&renderer,external_error)&&transitions.resident.frames==hidden_frames+1,
       "visible overlay prepared the same scene twice");
 check(transitions.resident.draw_shared(&renderer,0,1,1,rect,true,external_error)&&native_visible==scene(11),
       "overlay used stale hidden scene");
 transitions.external_presented();
 const auto before_uncover=native_swaps;
 check(transitions.draw(&renderer,{},{},true,false,rect)&&native_visible==scene(11)&&native_swaps==before_uncover+1,
       "movie stop failed to swap the retained scene");
 check(transitions.resident.frames==hidden_frames+1,"movie stop recomposed an intact offscreen scene");
 check(transitions.resident.scene_frame(&renderer,4,3,bytes,77,external_error),"overwrite target with CPU pixels");
 transitions.redraw();
 check(transitions.draw(&renderer,{},{},true,false,rect)&&native_visible==scene(11)&&transitions.resident.frames==hidden_frames+2,
       "same-sized CPU target was mistaken for the retained list");
 transitions.retain_list(list(2012,bytes));
 check(transitions.event(SDL_EVENT_RENDER_DEVICE_RESET),"reset during hidden movie");
 check(transitions.resident.initialize(&renderer,external_error)&&transitions.prepare_shared_scene(&renderer,external_error),
       "rebuild retained movie scene");
 check(transitions.resident.draw_shared(&renderer,0,1,1,rect,true,external_error)&&native_visible==bytes,
       "reset lost latest hidden scene");
 transitions.external_presented();
 const auto before_resume=native_swaps;
 check(transitions.draw(&renderer,{4,3,&bytes},{},true,false,rect),"list resumes after movie reset");
 check(native_visible==bytes&&native_swaps==before_resume+1,"movie reset skipped scene restoration");
 transitions.clear();
 {
  Presentation moved;
  auto snapshot=list(2040,bytes);
  auto& layer=snapshot.draws.front();
  layer.samples_x={3,2,1,0};layer.samples_y={0,1,2};
  const auto mirrored=materialize(snapshot);
  const auto* draws=snapshot.draws.data();
  const auto* samples=layer.samples_x.data();
  check(moved.submit_list(&renderer,std::move(snapshot)),"transfer scaled scene");
  check(moved.retained_list().draws.data()==draws&&moved.retained_list().draws.front().samples_x.data()==samples,
        "owner copied submitted draws or sample tables");
  check(native_visible==mirrored&&mirrored!=bytes,"transferred sample table changed output");
  const auto rendered=moved.resident.frames,swaps=native_swaps;
  moved.redraw();
  check(moved.draw(&renderer,{4,3,&bytes},{},true,false,rect)&&moved.retained_list().draws.data()==draws,
        "exposure copied the retained list");
  check(native_visible==mirrored&&moved.resident.frames==rendered&&native_swaps==swaps+1,
        "exposure must swap once without recomposing the list");
  check(moved.event(SDL_EVENT_RENDER_TARGETS_RESET),"invalidate transferred scene");
  check(moved.draw(&renderer,{4,3,&bytes},{},true,false,rect)&&native_visible==mirrored,
        "reset lost transferred sample tables");
  moved.clear();
 }
 Presentation repeated;
 check(repeated.submit_list(&renderer,list(2100,bytes)),"establish GPU frame");
 const auto before=native_swaps;
 for(int n=0;n<60;++n)check(repeated.submit_list(&renderer,list(2101+n,bytes)),"forced duplicate swap");
 repeated_before=native_swaps-before;
 const auto after=native_swaps;
 for(int n=0;n<60;++n)check(repeated.submit_list(&renderer,list(2201+n,bytes),true),"comparable duplicate");
 repeated_after=native_swaps-after;
 check(repeated_before==60&&repeated_after==0,"reuse avoids identical GPU swaps");
 check(native_visible==bytes,"duplicate still displays previous frame");
 repeated.redraw();const auto after_redraw=native_swaps;
 check(repeated.submit_list(&renderer,list(2300,bytes),true)&&native_swaps==after_redraw+1,"redraw invalidates reuse");
 repeated.external_presented();const auto after_external=native_swaps;
 check(repeated.submit_list(&renderer,list(2301,bytes),true)&&native_swaps==after_external+1,"external swap invalidates reuse");
 check(repeated.event(SDL_EVENT_RENDER_DEVICE_RESET),"context reset");
 const auto after_reset=native_swaps;
 check(repeated.submit_list(&renderer,list(2302,bytes),true)&&native_swaps==after_reset+1,"device reset invalidates reuse");
 const auto after_change=native_swaps;
 check(repeated.submit_list(&renderer,list(2303,scene(42)),true)&&native_swaps==after_change+1,"changed pixels still swap");
 check(native_visible==scene(42),"changed submission still presents exact pixels");
 repeated.clear();
 fail_swap=true;p.software();p.screen.changed();p.redraw();
 check(p.draw(&renderer,{4,3,&bytes},{},true,false,rect),"failed native swap falls back to SDL");
 check(!p.native_available(),"failed native owner remains disabled");const auto failed_native=native_swaps;
 auto failures=p.failures;check(!p.submit_list(&renderer,list(1001,bytes)),"disabled native list rejected");rejected_list_failures=p.failures-failures;
 p.screen.changed();p.redraw();check(p.draw(&renderer,{4,3,&bytes},{},true,false,rect),"retained rejected list draws with SDL");
 check(native_swaps==failed_native,"failed native owner never resumes swaps");
 check(p.event(SDL_EVENT_RENDER_DEVICE_RESET),"device reset permits native reinitialization");p.software();p.screen.changed();p.redraw();
 check(p.draw(&renderer,{4,3,&bytes},{},true,false,rect)&&p.native_available(),"reset recovers GLES owner");
 recovery_native=native_swaps-failed_native;check(recovery_native==1,"one native recovery swap");
#endif
 p.clear();std::cout<<"{\"status\":\"passed\",\"assertions\":"<<assertions<<",\"mixed_frames\":1000,\"mixed_native_swaps\":"<<mixed_native
 <<",\"mixed_sdl_presents\":"<<mixed_sdl<<",\"movie_top_down_rgba\":true,\"recovery_native_swaps\":"<<recovery_native
 <<",\"rejected_list_failure_count\":"<<rejected_list_failures
 <<",\"duplicate_swaps_forced\":"<<repeated_before<<",\"duplicate_swaps_comparable\":"<<repeated_after<<"}";
 eglMakeCurrent(egl,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(egl,surface);eglDestroyContext(egl,ctx);eglTerminate(egl);return 0;
}catch(const std::exception& e){std::cerr<<e.what();return 1;}}
'''


# Inject the actual owner-side reset and resume functions. ANGLE performs
# the EGL teardown, certification and swap. Only the provider and the movie
# registry are spies, with the real registry exercised by test_video_shared_texture.
BACKEND_PROBE = r'''
namespace recovery_probe {
Presentation presentation;
bool gpu_backend=true,gles3_available=true,force_cpu_backend=false,render_paused=false;
bool movie_surface_active=false,movie_texture_mode=false,movie_shared_surface=false,psp=false;
uint64_t shared_scene_revision=0,shared_scene_epoch=0;
bool psp_display_owned(){return psp;}
struct {bool busy=false;bool pending()const{return busy;}} frame_presenter;
namespace majiro::pixels {
 bool enabled=true;
 void display_lists(bool value){enabled=value;}
}
namespace majiro::android_host::video_shared {
 int registrations=0;
 void reset_share(){}
 void collect_retired(){}
 void retire_destroyed_context(EGLDisplay,EGLContext){}
 void set_share(EGLDisplay d,EGLContext c){
  check(d!=EGL_NO_DISPLAY&&c!=EGL_NO_CONTEXT&&d==presentation.resident.shared_display()&&
        c==presentation.resident.shared_context(),"registered a stale or uncertified context");
  ++registrations;
 }
}
// HOST_RESTORE
SDL_Renderer* renderer=nullptr;
bool movie_clear_background=true,shared_scene_is_cpu=false;
SDL_FRect movie_rect{0,0,4,3};
int movie_shared_generation=6,shared_drawn_movie_generation=0,shared_drawn_movie_sequence=0;
int screen_width=0,screen_height=0;
uint64_t shared_drawn_scene_epoch=0,screen_cpu_updates=0,shared_movie_frames=0,shared_movie_cpu_bytes_avoided=0;
std::vector<uint8_t> screen_pixels(){return {};}
int movie_shared_disabled_generation=0,cpu_refreshes=0;
void debug(const std::string&){}
void refresh_movie_frame(bool force_cpu){
 check(force_cpu&&!movie_shared_surface&&movie_shared_disabled_generation==movie_shared_generation,
       "movie fallback must disable the failed generation before requesting CPU pixels");
 ++cpu_refreshes;
}
namespace majiro::android_host::video_shared {
 struct Frame {
  GLuint texture=0;
  int width=1,height=1,sequence=0,generation=0,token=0;
  explicit operator bool()const{return texture!=0;}
 };
 GLuint texture=0;
 int sequence=0,releases=0,retired=0;
 bool fence_ok=true;
 Frame acquire_latest(int generation,int shown,int previous){
  check(eglGetCurrentContext()==presentation.resident.shared_context(),"wrong movie acquisition context");
  if(!sequence||(shown==generation&&previous==sequence))return {};
  return {texture,1,1,sequence,generation,sequence};
 }
 bool release(int token){
  check(token==sequence&&eglGetCurrentContext()==presentation.resident.shared_context(),"wrong movie fence context");
  ++releases;return fence_ok;
 }
 void retire(int token){check(token==sequence,"wrong retired token");++retired;}
}
// HOST_SHARED_DRAW
void verify_shared(SDL_Renderer& target){
 namespace video=majiro::android_host::video_shared;
 renderer=&target;
 movie_surface_active=movie_shared_surface=true;
 ++shared_scene_epoch;
 const auto original=eglGetCurrentContext();
 std::string error;
 auto& resident=presentation.resident;
 check(resident.initialize(renderer,error),"initialize shared display");
 check(resident.with_context([]{
  glGenTextures(1,&video::texture);glBindTexture(GL_TEXTURE_2D,video::texture);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
  const uint8_t white[]={255,255,255,255};
  glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,white);
  return true;
 },error),"create movie texture");
 const auto swaps=native_swaps;
 check(draw_shared_movie()&&native_swaps==swaps+1,"first movie background");
 const auto switches=resident.context_switch_calls;
 video::sequence=1;
 check(draw_shared_movie()&&native_visible==std::vector<uint8_t>(48,255),"decoded movie pixels");
 for(int n=0;n<16;++n)check(draw_shared_movie(),"duplicate movie poll");
 check(native_swaps==swaps+2&&video::releases==1,"duplicate poll consumed a frame");
 ++shared_scene_epoch;
 check(draw_shared_movie()&&native_swaps==swaps+3&&video::releases==2,"exposure must resample movie");
 check(resident.context_switch_calls==switches,"movie poll or fence switched contexts");
 ++video::sequence;fail_swap=true;
 check(!draw_shared_movie()&&video::releases==3&&video::retired==0&&eglGetCurrentContext()==original,
       "failed movie swap must release and restore SDL");
 check(!fail_swap&&native_swaps==swaps+3&&cpu_refreshes==1,"failed swap must force exactly one CPU fallback");
 ++movie_shared_generation;movie_shared_surface=true;video::fence_ok=false;
 check(!draw_shared_movie()&&video::retired==1&&eglGetCurrentContext()==original,
       "failed movie fence must retire and restore SDL");
 check(video::releases==4&&native_swaps==swaps+4&&cpu_refreshes==2,"failed fence after swap must force CPU fallback");
 check(resident.with_context([]{glDeleteTextures(1,&video::texture);return true;},error),"release movie texture");
 movie_surface_active=movie_shared_surface=false;
 presentation.clear();
}
void verify(SDL_Renderer& renderer){
 using majiro::android_host::video_shared::registrations;
 verify_shared(renderer);
 const auto bytes=scene(61);
 check(presentation.submit_list(&renderer,list(6000,bytes)),"pre-reset scene");
 for(auto type:{SDL_EVENT_DID_ENTER_FOREGROUND,SDL_EVENT_RENDER_DEVICE_RESET,SDL_EVENT_RENDER_TARGETS_RESET}){
  const auto previous=registrations;
  reset_presentation(type);reset_presentation(type);
  check(!gpu_backend&&!gles3_available&&!majiro::pixels::enabled,"reset must detach the provider");
  std::string error;
  check(presentation.resident.initialize(&renderer,error),"rebuild EGL owner");
  restore_backend_after_swap();
  check(!gles3_available&&registrations==previous,"premature registration before swap");
  const auto swaps=native_swaps;
  check(presentation.draw(&renderer,{},{},true,false,{}),"CPU recovery draw");
  check(native_visible==bytes&&native_swaps==swaps+1,"wrong recovery client");
  for(bool* block:{&movie_surface_active,&movie_texture_mode,&psp,&render_paused,&frame_presenter.busy}){
   *block=true;restore_backend_after_swap();*block=false;
   check(!gpu_backend&&registrations==previous,"restore crossed an active boundary");
  }
  restore_backend_after_swap();restore_backend_after_swap();
  check(gles3_available&&gpu_backend&&majiro::pixels::enabled&&registrations==previous+1&&
        native_swaps==swaps+1,"restore must register exactly once without drawing");
  check(presentation.submit_list(&renderer,list(6001+previous,bytes))&&native_visible==bytes,"post-reset GPU draw");
 }
 gpu_backend=false;majiro::pixels::display_lists(false);
 reset_presentation(SDL_EVENT_DID_ENTER_FOREGROUND);
 check(presentation.draw(&renderer,{},{},true,false,{}),"explicit CPU recovery");
 restore_backend_after_swap();
 check(gles3_available&&!gpu_backend&&!majiro::pixels::enabled,"forced CPU selection lost");
 const auto before_failure=registrations;
 reset_presentation(SDL_EVENT_RENDER_DEVICE_RESET);fail_swap=true;
 check(presentation.draw(&renderer,{},{},true,false,{}),"SDL fallback after failed swap");
 restore_backend_after_swap();
 check(!backend_restore&&!gles3_available&&registrations==before_failure,"failed GLES owner re-registered");
 presentation.clear();
}
}
'''


def available_modes(baseline):
    ready = all((baseline / name).is_file() for name in ("android/render_recovery.hpp", "android/gles3_display.hpp", "core/gles3_integer_display.hpp"))
    return ("before", "after") if ready else ("after",)


def presentation_checks():
    """Build the complete fixture before either EGL test instruments it."""
    host = (ROOT / "player/android/game_host.cpp").read_text(encoding="utf8")
    fallback = host[host.index("void fallback_shared_movie("):host.index("void publish_scene_revision(")]
    shared = host[host.index("bool draw_shared_movie(){"):host.index("int movie(lua_State* state)")]
    assert shared.count("presentation.external_presented();") == 2
    state = host[host.index("struct BackendRestore {"):host.index("std::atomic<bool> movie_shared_surface")]
    methods = host[host.index("void reset_presentation(Uint32 type)"):host.index("std::string render_stats(bool detailed=true)")]
    probe = BACKEND_PROBE.replace("// HOST_RESTORE", state + methods).replace("// HOST_SHARED_DRAW", fallback + shared)
    checks = CHECKS.replace("void movie_coordinate_checks(", probe + "\nvoid movie_coordinate_checks(")
    assert checks.count("recovery_probe::verify(renderer);") == 1
    assert host.index("if(force_cpu_backend)") < host.index("restore_backend_after_swap();") < host.index('lua_getglobal(lua, "PLAYER_TICK")')
    return checks


def run():
    folder = ROOT / "archive/2026-12/20261203_render_followup/single_swap"
    folder.mkdir(parents=True, exist_ok=True)
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    headers = include_headers(folder)
    (headers / "SDL3").mkdir(exist_ok=True)
    fake = FAKE_SDL + r'''
enum SDL_RendererLogicalPresentation{SDL_LOGICAL_PRESENTATION_DISABLED,SDL_LOGICAL_PRESENTATION_LETTERBOX,SDL_LOGICAL_PRESENTATION_STRETCH};
namespace fake{inline int logical_width=0,logical_height=0;inline SDL_FRect logical_rect{};inline SDL_RendererLogicalPresentation logical_mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;}
inline bool SDL_GetRenderLogicalPresentation(SDL_Renderer* r,int* w,int* h,SDL_RendererLogicalPresentation* mode){
 *w=fake::logical_width?fake::logical_width:r->w;*h=fake::logical_height?fake::logical_height:r->h;*mode=fake::logical_mode;return true;}
inline bool SDL_FlushRenderer(SDL_Renderer*){return true;}
inline bool SDL_GetRenderLogicalPresentationRect(SDL_Renderer* r,SDL_FRect* rect){
 *rect=fake::logical_rect.w>0?fake::logical_rect:SDL_FRect{0,0,float(r->w),float(r->h)};return true;}
'''
    (headers / "SDL3/SDL.h").write_text(fake, encoding="ascii")
    libraries = import_libraries(folder, environment)
    environment["PATH"] = str(ANGLE) + os.pathsep + environment["PATH"]
    baseline = folder.parent / "before/player"
    checks = presentation_checks()
    report = {"timestamp": timestamp(), "device_accessed": False,
              "baseline_available": "before" in available_modes(baseline),
              "scope": "Actual ANGLE EGL/GLES production Gles3Display + Presentation; 1000 full RGBA comparisons and swap counts; movie rectangles with mismatched GPU/CPU sizes, no prior scene, native/double-size clients, disabled logical mode, letterbox offset and stretch"}
    for mode in available_modes(baseline):
        target = folder / mode
        for part in ("android", "core"):
            directory = target / "player" / part
            directory.mkdir(parents=True, exist_ok=True)
            for source in (ROOT / "player" / part).glob("*.hpp"):
                shutil.copy2(source, directory / source.name)
            if mode == "before":
                for source in (baseline / part).glob("*.hpp"):
                    shutil.copy2(source, directory / source.name)
        source = target / "20261203_single_swap.cpp"
        source.write_text(checks, encoding="ascii")
        binary = target / "single_swap.exe"
        args = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/DNOMINMAX", "/DMAJIRO_GLES3_TEST",
                "/DTEST_AFTER=" + ("1" if mode == "after" else "0"), "/I" + str(headers),
                "/I" + str(target / "player/android"), "/I" + str(target / "player/core"), str(source),
                "/Fo" + str(target) + os.sep, "/Fe" + str(binary), *map(str, libraries)]
        result = subprocess.run(args, cwd=target, env=environment, capture_output=True, timeout=120)
        (target / "20261203_compile.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(result.stdout.decode("utf8", "replace")[-6000:])
        result = subprocess.run([str(binary)], cwd=target, env=environment, capture_output=True, timeout=120)
        (target / "20261203_run.txt").write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(mode + ": " + (result.stdout + result.stderr).decode("utf8", "replace"))
        report[mode] = json.loads(result.stdout)
        binary.unlink(missing_ok=True)
        for path in target.glob("*.obj"):
            path.unlink()
    report["status"] = "passed"
    write_json(ROOT / "reports/single_swap_presentation_tests.json", report)
    write_json(folder / "20261203_report.json", report)
    print(json.dumps(report))
    return report


if __name__ == "__main__":
    run()
