"""Focused native host/image optimization checks; no Android build or device audit."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, read_json


def execute(command, *, env, cwd):
    result = subprocess.run(list(map(str, command)), cwd=cwd, env=env,
                            capture_output=True, timeout=180)
    output = result.stdout + result.stderr
    if result.returncode:
        raise RuntimeError("command failed: " + " ".join(map(str, command)) + "\n" +
                           output.decode("utf-8", "replace"))
    return result.stdout


def source_contracts():
    host = (ROOT / "player/android/game_host.cpp").read_text(encoding="utf8")
    switches = (
        "MAJIRO_JNI_CACHE", "MAJIRO_DIAGNOSTICS_OPTIMIZED", "MAJIRO_HOST_ACTION_STRINGS",
        "MAJIRO_PRESENT_RECEIPT_BATCH", "MAJIRO_IMAGE_ASSET_PRODUCER",
        "MAJIRO_IMAGE_CACHE_SHARE", "MAJIRO_IMAGE_LRU", "MAJIRO_IMAGE_RLE_BLOCKS",
    )
    assert all(name in host or name in (ROOT / "player/core/majiro_image.cpp").read_text(encoding="utf8")
               for name in switches)
    assert "diagnostics_optimized?10000:1500" in host
    assert "static constexpr size_t capacity=2" in host
    assert "write_debug_java(text,false)" in host and "write_debug_java(text,true)" in host
    assert host.index("diagnostic_queue.reset()") < host.rindex("release_jni()")
    assert 'action_name=="begin"' in host
    assert 'action_name=="play"||action_name=="replace"' in host
    assert "HOST(image_asset)" not in host
    assert "guarded<image_asset,false>" in host and "guarded<image_asset>" in host
    assert host.count("NewGlobalRef") == 1
    assert host.count("DeleteGlobalRef(bridge)") == 1
    batched = host[host.rindex("void schedule_presentation_with_receipt"):]
    batched = batched[:batched.index("void dispatch_presentation")]
    assert batched.count("logic_executor->post") == 1
    assert "frame_presenter.acknowledge" in batched
    assert "schedule_presentation_with_receipt({},complete,overlap)" in host
    for counter in ("image_cache_moved_insertion_bytes", "image_cache_output_copy_bytes",
                    "image_dependency_shared_loads", "image_cache_eviction_scan_entries",
                    "jni_method_hits", "diagnostic_queue_dropped", "present_receipt_batches"):
        assert counter in host
    return {"switches": list(switches), "present_receipt_owner_posts": 1,
            "diagnostic_queue_capacity": 2, "status_interval_ms": 10000}


def present_receipt_contract(folder, environment):
    host = (ROOT / "player/android/game_host.cpp").read_text(encoding="utf8")
    start = host.rindex("void schedule_presentation_with_receipt")
    function = host[start:host.index("\nvoid dispatch_presentation", start)]
    source = folder / "present_receipt.cpp"
    binary = folder / "present_receipt.exe"
    source.write_text(r'''#include "owner_executor.hpp"
#include "ordered_presenter.hpp"
#include <iostream>
#include <stdexcept>
majiro::OwnerExecutor* logic_executor=nullptr;
majiro::render::OrderedPresenter frame_presenter;
bool async_presenter=true;
''' + function + r'''
void check(bool value){if(!value)throw std::runtime_error("receipt contract");}
int main(){
    majiro::OwnerExecutor worker;logic_executor=&worker;
    int draws=0,receipts=0;
    for(int i=0;i<500;++i)worker.run([&]{
        schedule_presentation_with_receipt([&]{++draws;},[&]{check(draws==receipts+1);++receipts;},false);
    },[&]{frame_presenter.drain();});
    frame_presenter.drain();check(draws==500&&receipts==500);
    int order=0;
    worker.run([&]{
        schedule_presentation_with_receipt([&]{check(order++==0);},[&]{check(order++==1);},true);
    });
    check(order==0&&frame_presenter.pending());
    worker.run([&]{
        schedule_presentation_with_receipt([&]{check(order++==2);},[&]{check(order++==3);},false);
    });
    check(order==4&&!frame_presenter.pending());
    // A repeated CPU request can return OK unchanged without supplying a
    // second draw. Only the explicit request releases the pending boundary.
    const auto before=frame_presenter.drawn;
    worker.run([&]{
        schedule_presentation_with_receipt([&]{check(order++==4);},[&]{check(order++==5);},true);
        schedule_presentation_with_receipt({},[&]{check(order++==6);},true);
    });
    check(order==4&&frame_presenter.pending());
    worker.run([&]{schedule_presentation_with_receipt({},[&]{check(order++==7);},false);});
    check(order==8&&!frame_presenter.pending()&&frame_presenter.drawn==before+1);
    schedule_presentation_with_receipt({},[&]{check(order++==8);},false);
    check(order==9&&frame_presenter.drawn==before+1);
    bool failed=false;
    worker.run([&]{
        schedule_presentation_with_receipt([]{throw std::runtime_error("staged failure");},[&]{++receipts;},true);
    });
    try{worker.run([&]{
        schedule_presentation_with_receipt({},[&]{++receipts;},false);
    });}catch(...){failed=true;}
    check(failed&&receipts==500&&!frame_presenter.pending());frame_presenter.clear();
    failed=false;
    try{worker.run([&]{
        schedule_presentation_with_receipt([]{throw std::runtime_error("injected");},[&]{++receipts;},false);
    },[&]{frame_presenter.drain();});}catch(...){failed=true;}
    check(failed&&receipts==500);frame_presenter.clear();
    async_presenter=false;
    worker.run([&]{schedule_presentation_with_receipt({},[&]{check(order++==9);},false);});
    check(order==10);
    for(int i=0;i<500;++i)worker.run([&]{
        schedule_presentation_with_receipt([&]{++draws;},[&]{++receipts;},false);
    });
    check(draws==1000&&receipts==1000);logic_executor=nullptr;
    std::cout<<"{\"status\":\"passed\",\"draws\":1000,\"receipts\":1000,\"failure_receipts\":0}";
}
''', encoding="ascii")
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    execute([str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8",
             "/I" + str(ROOT / "player/core"), str(source),
             "/Fo" + str(folder) + os.sep, "/Fe:" + str(binary)], env=environment, cwd=folder)
    return json.loads(execute([str(binary)], env=environment, cwd=folder))


def main():
    folder_parent = ROOT / "archive/2026-12"
    folder_parent.mkdir(parents=True, exist_ok=True)
    contracts = source_contracts()
    with tempfile.TemporaryDirectory(prefix="native_host_image_h1h3_", dir=folder_parent) as temporary:
        folder = Path(temporary)
        environment = msvc_environment()
        compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
        binary = folder / "native_host_image_h1h3.exe"
        compile_command = [
            str(compiler), "/nologo", "/std:c++20", "/EHsc", "/O2", "/utf-8",
            "/I" + str(ROOT / "player/core"), "/I" + str(ROOT / "player/android"),
            str(ROOT / "player/core/majiro_image.cpp"),
            str(ROOT / "scripts/tests/native_host_image_h1h3_probe_20261210.cpp"),
            "/Fo" + str(folder) + os.sep, "/Fe:" + str(binary),
        ]
        execute(compile_command, env=environment, cwd=folder)
        runs = {}
        for label, enabled in (("after", "1"), ("fallback", "0")):
            child = environment.copy()
            child["MAJIRO_IMAGE_RLE_BLOCKS"] = enabled
            output = execute([str(binary)], env=child, cwd=folder)
            runs[label] = json.loads(output)
        assert runs["after"]["rle_hash"] == runs["fallback"]["rle_hash"]
        assert runs["after"]["rle_cases"] == runs["fallback"]["rle_cases"] == 4
        assert runs["after"]["shared_lifetime_verified"]
        receipt_contract = present_receipt_contract(folder, environment)
        tools = read_json(ROOT / "reports/android_toolchain.json")
        clang = Path(tools["sdk"]) / "ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
        execute([
            str(clang), "--target=aarch64-linux-android26", "-std=c++20", "-fsyntax-only",
            "-DMAJIRO_DEBUG_BRIDGE", "-I" + str(ROOT / "player/core"),
            "-I" + str(ROOT / "references/player/lua/src"),
            "-I" + str(ROOT / "references/player/SDL3/include"),
            str(ROOT / "player/android/game_host.cpp"),
        ], env=os.environ.copy(), cwd=ROOT)
    after, fallback = runs["after"], runs["fallback"]
    report = {
        "status": "passed",
        "device_accessed": False,
        "android_build_run": False,
        "scope": "Windows x64 pixel/cache probe and ARM64 host syntax only",
        "contracts": contracts,
        "rle": {
            "cases_per_variant": after["rle_cases"],
            "iterations_per_variant": after["rle_iterations"],
            "pixels_per_iteration": after["rle_pixels_per_iteration"],
            "hash_equal": True,
            "after_ms": after["rle_ms"], "fallback_ms": fallback["rle_ms"],
            "speedup": fallback["rle_ms"] / max(after["rle_ms"], 1e-9),
        },
        "lru": {
            "insertions": after["lru_benchmark_insertions"],
            "capacity": after["lru_benchmark_capacity"],
            "scan_entries_after": after["lru_benchmark_scan_after"],
            "scan_entries_fallback": after["lru_benchmark_scan_fallback"],
            "scan_reduction_pct": 100 * (1 - after["lru_benchmark_scan_after"] /
                                           after["lru_benchmark_scan_fallback"]),
            "after_ms": after["lru_benchmark_ms_after"],
            "fallback_ms": after["lru_benchmark_ms_fallback"],
        },
        "shared_dependency_lifetime": True,
        "present_receipt": receipt_contract,
        "arm64_host_syntax": "passed",
    }
    print(json.dumps(report, ensure_ascii=True))
    return report


if __name__ == "__main__":
    main()
