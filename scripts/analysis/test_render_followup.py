"""Same-input pre/post real GLES glyph batching measurements."""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / p) for p in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, timestamp, write_json
from gles_test_support import ANGLE, import_libraries, include_headers

GL_CHECKS = r'''
#if TEST_BASELINE
#define IntegerDisplay BeforeIntegerDisplay
#include "before_gles3.hpp"
#undef IntegerDisplay
#endif
#include "gles3_integer_display.hpp"
#include <EGL/egl.h>
#include <chrono>
#include <iostream>
#include <random>
using namespace majiro::render;
void check(bool ok,const std::string& error){if(!ok)throw std::runtime_error(error);}
int main(){try{
 EGLDisplay egl=eglGetDisplay(EGL_DEFAULT_DISPLAY);EGLint major,minor;
 check(eglInitialize(egl,&major,&minor),"eglInitialize");eglBindAPI(EGL_OPENGL_ES_API);
 EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
 EGLConfig config;EGLint count;check(eglChooseConfig(egl,attrs,&config,1,&count)&&count,"config");
 EGLint ctxattrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};auto ctx=eglCreateContext(egl,config,EGL_NO_CONTEXT,ctxattrs);
 EGLint surfattrs[]={EGL_WIDTH,128,EGL_HEIGHT,128,EGL_NONE};auto surface=eglCreatePbufferSurface(egl,config,surfattrs);
 check(eglMakeCurrent(egl,surface,surface,ctx),"makeCurrent");
#if TEST_BASELINE
 BeforeIntegerDisplay before;
#endif
 IntegerDisplay after;std::string error;std::mt19937 rng(137);
 auto bytes=std::make_shared<std::vector<uint8_t>>(16*16*4);for(auto& b:*bytes)b=uint8_t(rng());
 Texture texture{1,16,16,bytes};DisplayList list{1280,720,0x725634,1,{}};
 constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
 for(int c=0;c<40;++c)for(int n=0;n<9;++n){Draw d;d.texture=texture;d.source_alpha=true;
  d.kind=n==8?Draw::glyph_foreground:Draw::glyph_outline;d.color=n==8?0xbfedcba9:0xbf000000;
  unit_rectangle(d,list.width,list.height,0,0,16,16,100+c*20+offsets[n][0],600+offsets[n][1]);list.draws.push_back(d);}
 auto verify=[&](const DisplayList& value){std::vector<uint8_t> b;
#if TEST_BASELINE
  std::vector<uint8_t> a;check(before.render(value,error)&&before.read(a,error),error);
#endif
  check(after.render(value,error)&&after.read(b,error),error);
#if TEST_BASELINE
  check(a==b,"RGBA changed during batching");
#endif
  for(size_t p=3;p<b.size();p+=4)b[p]=255;
  check(b==materialize(value),"CPU reference mismatch");};
 verify(list);uint64_t exact=1;
 // Overlapping characters, clipped edges, transparent outlines and reset.
 for(int trial=0;trial<40;++trial){auto variant=list;variant.draws.clear();
  for(int c=0;c<20;++c)for(int n=0;n<9;++n){Draw d;d.texture=texture;d.source_alpha=true;
   d.kind=n==8?Draw::glyph_foreground:Draw::glyph_outline;d.color=uint32_t(rng());
   unit_rectangle(d,variant.width,variant.height,0,0,16,16,(c*int(trial%21))-10+offsets[n][0],int(trial%3)*12+offsets[n][1]);
   if(d.right>d.left&&d.bottom>d.top)variant.draws.push_back(d);}
  verify(variant);++exact;}
#if TEST_BASELINE
 before.invalidate();
#endif
 after.invalidate();verify(list);++exact;
 auto measure=[&](auto& renderer){std::vector<double> times;for(int n=0;n<5;++n)check(renderer.render(list,error),error);glFinish();
  for(int batch=0;batch<9;++batch){auto start=std::chrono::steady_clock::now();
   for(int n=0;n<10;++n){check(renderer.render(list,error),error);glFinish();}
   times.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/10);}
  std::sort(times.begin(),times.end());return times[4];};
#if TEST_BASELINE
 const auto olddraws=before.draws;auto before_us=measure(before);
#endif
 const auto newdraws=after.draws,newblits=after.blits;
 auto after_us=measure(after);
 std::cout<<"{\"status\":\"passed\",\"renderer\":\""<<glGetString(GL_RENDERER)<<"\",\"exact_rgba_frames\":"<<exact
  <<",\"characters\":40,\"after_draws\":"<<(after.draws-newdraws)/95
  <<",\"after_blits\":"<<(after.blits-newblits)/95<<",\"after_us\":"<<after_us
#if TEST_BASELINE
  <<",\"before_draws\":"<<(before.draws-olddraws)/95<<",\"before_blits\":"<<(before.draws-olddraws)/95
  <<",\"before_us\":"<<before_us
#endif
  <<"}";
#if TEST_BASELINE
 before.clear();
#endif
 after.clear();eglMakeCurrent(egl,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
 eglDestroySurface(egl,surface);eglDestroyContext(egl,ctx);eglTerminate(egl);return 0;
}catch(const std::exception& e){std::cerr<<e.what();return 1;}}
'''


def glyph_source(baseline):
    return "#define TEST_BASELINE " + str(int(baseline.is_file())) + "\n" + GL_CHECKS


def run():
    folder = ROOT / "archive/2026-12/20261203_render_followup/render_bench"
    folder.mkdir(parents=True, exist_ok=True)
    baseline = folder.parent / "before/player/core/gles3_integer_display.hpp"
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    include = include_headers(folder)
    report = {"timestamp": timestamp(), "status": "running", "device_accessed": False,
              "baseline_available": baseline.is_file(),
              "scope": "Windows ANGLE actual GLES with glFinish; direct full RGBA comparisons; CPU scanning uses test_texture_scan_followup.py"}
    def execute(label, source, includes, libraries=()):
        cpp, binary = folder / (label + ".cpp"), folder / (label + ".exe")
        cpp.write_text(source, encoding="ascii")
        command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/DNOMINMAX", "/fp:strict",
                   "/I" + str(include), *["/I" + str(p) for p in includes], str(cpp),
                   "/Fo" + str(folder / (label + ".obj")), "/Fe" + str(binary), *map(str, libraries)]
        for action, arguments in (("compile", command), ("run", [str(binary)])):
            result = subprocess.run(arguments, cwd=folder, env=environment, capture_output=True, timeout=180)
            (folder / (label + "_" + action + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(label + " " + action + " failed: " + result.stdout.decode("utf8", "replace")[-3000:] + result.stderr.decode("utf8", "replace"))
        return json.loads(result.stdout)
    libraries = import_libraries(folder, environment)
    environment["PATH"] = str(ANGLE) + os.pathsep + environment["PATH"]
    if baseline.is_file():
        (folder / "before_gles3.hpp").write_bytes(baseline.read_bytes())
    report["glyph_batch"] = execute("glyph_batch", glyph_source(baseline), [folder, ROOT / "player/core"], libraries)
    report["status"] = "passed"
    report["evidence"] = str(folder.relative_to(ROOT))
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/render_followup_tests.json", report)
    print(json.dumps(report))
    return report


if __name__ == "__main__":
    run()
