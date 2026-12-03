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
 auto bytes=scene(7);const std::vector<uint8_t> video{255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};
 auto expected=bytes;for(int y=0;y<2;++y)for(int x=0;x<2;++x)std::copy_n(video.data()+(y*2+x)*4,4,expected.data()+((y+1)*4+x+1)*4);
 p.software();p.screen.changed();p.movie.changed();p.redraw();auto old_native=native_swaps;
 check(p.draw(&renderer,{4,3,&bytes},{2,2,&video},true,true,rect),"CPU movie fallback submission");
 check((native_swaps!=old_native?native_visible:renderer.visible)==expected,"CPU movie top-down four corner colors");
 uint64_t recovery_native=0,rejected_list_failures=0;
#if TEST_AFTER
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
 check(native_visible==bytes,"external shared movie leaves no retained overlay");transitions.clear();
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
 <<",\"rejected_list_failure_count\":"<<rejected_list_failures<<"}";
 eglMakeCurrent(egl,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(egl,surface);eglDestroyContext(egl,ctx);eglTerminate(egl);return 0;
}catch(const std::exception& e){std::cerr<<e.what();return 1;}}
'''


def available_modes(baseline):
    ready = all((baseline / name).is_file() for name in ("android/render_recovery.hpp", "android/gles3_display.hpp", "core/gles3_integer_display.hpp"))
    return ("before", "after") if ready else ("after",)


def run():
    folder = ROOT / "archive/2026-12/20261203_render_followup/single_swap"
    folder.mkdir(parents=True, exist_ok=True)
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    headers = include_headers(folder)
    (headers / "SDL3").mkdir(exist_ok=True)
    fake = FAKE_SDL + "\ninline bool SDL_FlushRenderer(SDL_Renderer*){return true;}\ninline bool SDL_GetRenderLogicalPresentationRect(SDL_Renderer* r,SDL_FRect* rect){*rect={0,0,float(r->w),float(r->h)};return true;}\n"
    (headers / "SDL3/SDL.h").write_text(fake, encoding="ascii")
    libraries = import_libraries(folder, environment)
    environment["PATH"] = str(ANGLE) + os.pathsep + environment["PATH"]
    baseline = folder.parent / "before/player"
    # Both successful shared-movie branches must retire the prior layout
    # receipt. Runtime checks above verify the effect against actual EGL.
    host = (ROOT / "player/android/game_host.cpp").read_text(encoding="utf8")
    shared = host[host.index("bool draw_shared_movie(){"):host.index("int movie(lua_State* state)")]
    assert shared.count("presentation.external_presented();") == 2
    report = {"timestamp": timestamp(), "device_accessed": False,
              "baseline_available": "before" in available_modes(baseline),
              "scope": "Actual ANGLE EGL/GLES production Gles3Display + Presentation; SDL CPU pixel oracle; 1000 full RGBA comparisons and explicit swap counts; no hashes"}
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
        source.write_text(CHECKS, encoding="ascii")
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
