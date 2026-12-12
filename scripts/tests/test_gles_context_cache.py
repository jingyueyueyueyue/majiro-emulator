"""Count EGL context switches in the production presentation owner."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / name) for name in ("build", "convert", "tests")]
from build_player_core import msvc_environment
from port_common import ROOT, archive_dir, timestamp, write_json
from test_render_pipeline_recovery import FAKE_SDL
from test_single_swap_presentation import available_modes, presentation_checks
from gles_test_support import ANGLE, import_libraries, include_headers


def instrumented_checks():
    hook = '''static uint64_t egl_context_switches=0;
static uintptr_t last_make_target=0;static EGLBoolean last_make_result=EGL_TRUE;
static EGLBoolean counted_make_current(EGLDisplay d,EGLSurface draw,EGLSurface read,EGLContext context){
 ++egl_context_switches;last_make_target=reinterpret_cast<uintptr_t>(context);last_make_result=eglMakeCurrent(d,draw,read,context);return last_make_result;
}
'''
    text = presentation_checks()
    assert text.count('#define eglSwapBuffers counted_swap') == 1
    text = text.replace('#define eglSwapBuffers counted_swap', hook + '#define eglMakeCurrent counted_make_current\n#define eglSwapBuffers counted_swap')
    text = text.replace('#undef eglSwapBuffers', '#undef eglMakeCurrent\n#undef eglSwapBuffers')
    anchor = ' const auto mixed_native=native_swaps;const auto mixed_sdl=fake::presents;'
    replacement = anchor + '''
 const auto mixed_context_switches=egl_context_switches;
#if TEST_AFTER
 const auto mixed_context_retentions=p.resident.context_retentions;
#endif
'''
    assert text.count(anchor) == 1
    text = text.replace(anchor, replacement)
    anchor = ' <<",\\"mixed_sdl_presents\\":"<<mixed_sdl<<",\\"movie_top_down_rgba\\":true'
    replacement = ' <<",\\"mixed_sdl_presents\\":"<<mixed_sdl<<",\\"mixed_context_switches\\":"<<mixed_context_switches\n' \
                  '#if TEST_AFTER\n <<",\\"mixed_context_retentions\\":"<<mixed_context_retentions\n#endif\n' \
                  ' <<",\\"movie_top_down_rgba\\":true'
    assert text.count(anchor) == 1
    text = text.replace(anchor, replacement)
    submission = 'check(p.submit_list(&renderer,list(n,bytes)),"GPU list submission");'
    assert text.count(submission) == 1
    text = text.replace(submission, 'check(p.submit_list(&renderer,list(n,bytes)),(std::to_string(n)+": "+p.last_error).c_str());')
    failure = ' check(p.draw(&renderer,{4,3,&bytes},{},true,false,rect),"failed native swap falls back to SDL");'
    assert text.count(failure) == 1
    text = text.replace(failure, failure + '\n#if TEST_AFTER\n check(eglGetCurrentContext()==ctx,(std::to_string(reinterpret_cast<uintptr_t>(eglGetCurrentContext()))+" != "+std::to_string(reinterpret_cast<uintptr_t>(ctx))+" switches "+std::to_string(p.resident.context_switch_calls)+" egl "+std::to_string(eglGetError())+" last "+std::to_string(last_make_target)+" ok "+std::to_string(last_make_result)).c_str());\n#endif')
    clear = ' p.clear();std::cout'
    assert text.count(clear) == 1
    text = text.replace(clear, ' p.clear();\n#if TEST_AFTER\n check(eglGetCurrentContext()==ctx,"context destruction restores SDL context");\n#endif\n std::cout')
    return text


def run():
    folder = archive_dir("gles_context_cache")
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
    baseline = ROOT / "archive/2026-12/20261203_render_followup/before/player"
    checks = instrumented_checks()
    report = {"timestamp": timestamp(), "device_accessed": False,
              "scope": "Production Gles3Display and Presentation on actual ANGLE EGL; context switches measured at the end of 1000 alternating CPU/GPU presentations",
              "evidence": str(folder.relative_to(ROOT))}
    try:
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
            source = target / "context_cache.cpp"
            source.write_text(checks, encoding="ascii")
            binary = target / "context_cache.exe"
            arguments = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/MT", "/DNOMINMAX", "/DMAJIRO_GLES3_TEST",
                         "/DTEST_AFTER=" + ("1" if mode == "after" else "0"), "/I" + str(headers),
                         "/I" + str(target / "player/android"), "/I" + str(target / "player/core"), str(source),
                         "/Fo" + str(target) + os.sep, "/Fe" + str(binary), *map(str, libraries)]
            result = subprocess.run(arguments, cwd=target, env=environment, capture_output=True, timeout=120)
            (target / "compile.log").write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(mode + " context-cache compilation failed")
            result = subprocess.run([str(binary)], cwd=target, env=environment, capture_output=True, timeout=120)
            (target / "run.log").write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(mode + ": " + (result.stdout + result.stderr).decode("utf8", "replace"))
            report[mode] = json.loads(result.stdout)
        after = report["after"]
        assert after["mixed_context_switches"] <= 4, after
        assert after["mixed_context_retentions"] >= 1, after
        if "before" in report:
            before = report["before"]["mixed_context_switches"]
            assert after["mixed_context_switches"] * 10 < before, report
            report["context_switch_reduction_percent"] = round((before - after["mixed_context_switches"]) * 100 / before, 2)
        report["status"] = "passed"
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/gles_context_cache_tests.json", report)
        print(json.dumps(report, ensure_ascii=False))
        return report
    finally:
        for path in folder.rglob("*"):
            if path.is_file() and path.suffix.lower() in {".obj", ".exe", ".lib", ".exp", ".def"}:
                path.unlink()
        shutil.rmtree(headers, ignore_errors=True)


if __name__ == "__main__":
    run()
