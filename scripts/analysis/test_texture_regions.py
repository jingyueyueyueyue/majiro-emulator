"""Compare production texture uploads against the archived row-band baseline."""
from pathlib import Path
import json
import os
import statistics
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, archive_dir, sha256, timestamp, write_json
from dependency_restore_render_test import FAKE_SDL


CHECKS = r'''
#include "render_recovery.hpp"
#include <chrono>
#include <iostream>
#include <random>
using namespace majiro::android_host;
void require(bool ok){if(!ok)throw std::runtime_error("texture pixel mismatch");}
void patch(std::vector<uint8_t>& data,int width,int x,int y,int w,int h,uint8_t value){
 for(int row=y;row<y+h;++row)for(int col=x;col<x+w;++col)
  for(int c=0;c<4;++c)data[(size_t(row)*width+col)*4+c]=uint8_t(value+c);
}
uint64_t checksum(const std::vector<uint8_t>& data){
 uint64_t value=14695981039346656037ull;
 for(auto byte:data){value^=byte;value*=1099511628211ull;}return value;
}
int main(){
 SDL_Renderer renderer;std::string error;constexpr int w=1280,h=720;
 std::cout<<"{\"cases\":[";
 for(int kind=0;kind<5;++kind){
  std::vector<uint8_t> a(size_t(w)*h*4,0),b=a;
  if(kind==0){patch(b,w,24,16,32,24,37);patch(b,w,600,650,120,24,91);}
  if(kind==1)patch(b,w,400,200,180,64,123);
  if(kind==2)patch(b,w,120,40,400,600,154);
  if(kind==3)patch(b,w,0,0,w,h,211);
  if(kind==4)for(int y=0;y<h;y+=34)patch(b,w,(y*11)%w,y,1,1,77);
  std::vector<double> samples;uint64_t bytes=0,calls=0;
  for(int sample=0;sample<7;++sample){
   TextureCache cache;require(cache.upload(&renderer,w,h,a,"screen",error));
   auto began=std::chrono::steady_clock::now();auto old_bytes=cache.uploaded_bytes,old_calls=cache.uploads;
   for(int i=0;i<80;++i){
    auto& previous=i%2?b:a;auto& next=i%2?a:b;
    require(cache.changed_frame(w,h,previous,next));
    require(cache.upload(&renderer,w,h,next,"screen",error));
   }
   samples.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-began).count()/80);
   bytes=(cache.uploaded_bytes-old_bytes)/80;calls=(cache.uploads-old_calls)/80;
   require(cache.get()->pixels==a);cache.clear();
  }
  TextureCache cache;require(cache.upload(&renderer,w,h,a,"screen",error));
  require(cache.changed_frame(w,h,a,b));require(cache.upload(&renderer,w,h,b,"screen",error));
  require(cache.get()->pixels==b);const auto hash=checksum(cache.get()->pixels);
  // Pending updates must preserve earlier patches, including reverted pixels.
  auto c=b;patch(c,w,700,400,4,4,99);cache.changed_frame(w,h,b,c);
  auto d=c;patch(d,w,800,550,4,4,133);cache.changed_frame(w,h,c,d);
  require(cache.upload(&renderer,w,h,d,"screen",error)&&cache.get()->pixels==d);
  auto e=d;patch(e,w,100,100,4,4,144);cache.changed_frame(w,h,d,e);fake::failure=fake::UPDATE;
  require(!cache.upload(&renderer,w,h,e,"screen",error));
  require(cache.upload(&renderer,w,h,e,"screen",error)&&cache.get()->pixels==e);
  cache.invalidate();require(cache.upload(&renderer,w,h,e,"screen",error)&&cache.get()->pixels==e);
  cache.clear();
  if(kind)std::cout<<",";
  const char* names[]={"separated_ui","dialogue_patch","large_sprite","full_frame","fragmented"};
  std::cout<<"{\"case\":\""<<names[kind]<<"\",\"upload_bytes\":"<<bytes<<",\"update_calls\":"<<calls
   <<",\"rgba_fnv1a64\":\""<<std::hex<<hash<<std::dec<<"\",\"microseconds\":[";
  for(size_t i=0;i<samples.size();++i){if(i)std::cout<<",";std::cout<<samples[i];}std::cout<<"]}";
 }
 // Random batches validate upload coverage across region overflow and resets.
 std::mt19937 random(137);TextureCache cache;
 std::vector<uint8_t> pixels(size_t(w)*h*4,0);require(cache.upload(&renderer,w,h,pixels,"screen",error));
 for(int i=0;i<200;++i){auto next=pixels;
  patch(next,w,int(random()%(w-24)),int(random()%(h-24)),24,24,uint8_t(random()));
  cache.changed_frame(w,h,pixels,next);pixels.swap(next);
  if(i%11==10)require(cache.upload(&renderer,w,h,pixels,"screen",error)&&cache.get()->pixels==pixels);
 }
 require(cache.upload(&renderer,w,h,pixels,"screen",error)&&cache.get()->pixels==pixels);cache.clear();
 require(fake::allocations==fake::destroyed);
 std::cout<<"],\"random_batches\":200,\"status\":\"passed\"}";
}
'''


def run():
    folder = archive_dir("texture_regions")
    include = folder / "include/SDL3"
    include.mkdir(parents=True)
    (include / "SDL.h").write_text(FAKE_SDL, encoding="ascii")
    source = folder / "texture_regions.cpp"
    source.write_text(CHECKS, encoding="ascii")
    before = ROOT / "archive/2026-12/20261203_performance_p0/before/player/android/render_recovery.hpp"
    current = ROOT / "player/android/render_recovery.hpp"
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    rows = {}
    versions = ([("before", before)] if before.is_file() else []) + [("after", current)]
    for label, header in versions:
        binary = folder / (label + ".exe")
        command = [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8",
                   "/I" + str(folder / "include"), "/I" + str(header.parent),
                   "/I" + str(ROOT / "player/android"), str(source),
                   "/Fo" + str(folder / (label + ".obj")), "/Fe" + str(binary)]
        for action, args in (("compile", command), ("run", [str(binary)])):
            result = subprocess.run(args, cwd=folder, env=environment, capture_output=True, timeout=120)
            (folder / (label + "_" + action + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(label + " " + action + " failed: " + str(folder))
        rows[label] = json.loads(result.stdout)
    comparisons = []
    assert rows["after"]["cases"][0]["upload_bytes"] <= 32768
    assert rows["after"]["cases"][1]["upload_bytes"] <= 65536
    for old, new in zip(rows.get("before", {}).get("cases", []), rows["after"]["cases"]):
        assert old["case"] == new["case"] and old["rgba_fnv1a64"] == new["rgba_fnv1a64"]
        comparisons.append({"case": old["case"], "before_bytes": old["upload_bytes"],
                            "after_bytes": new["upload_bytes"],
                            "bytes_reduction_pct": round(100 * (1 - new["upload_bytes"] / old["upload_bytes"]), 2),
                            "before_us": statistics.median(old["microseconds"]),
                            "after_us": statistics.median(new["microseconds"]),
                            "before_calls": old["update_calls"], "after_calls": new["update_calls"],
                            "rgba_fnv1a64": new["rgba_fnv1a64"]})
    report = {"status": "passed", "timestamp": timestamp(), "comparisons": comparisons, "raw": rows,
              "source_sha256": {str(path.relative_to(ROOT)): sha256(path) for _, path in versions},
              "device_accessed": False, "evidence": str(folder.relative_to(ROOT)),
              "scope": "1280x720 production TextureCache, deterministic SDL upload emulator; actual bytes and pixel checksums",
              "limits": "Desktop CPU timings include simulated texture copies; no Android GPU/FPS claim."}
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/texture_regions_tests.json", report)
    for path in folder.glob("*.obj"):
        path.unlink()
    for path in folder.glob("*.exe"):
        path.unlink()
    print(json.dumps(comparisons))
    return report


if __name__ == "__main__":
    run()
