"""Verify ordered receipts, bounded frames and actual owner/logic overlap."""
from pathlib import Path
import json
import os
import statistics
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, archive_dir, sha256, timestamp, write_json

TEST = r'''
#include "owner_executor.hpp"
#include "ordered_presenter.hpp"
#include "frame_publication.hpp"
#include <atomic>
#include <iostream>
#include <vector>
using namespace std::chrono;
void check(bool value){if(!value)throw std::runtime_error("present pipeline invariant failed");}
void logic_load(){auto end=steady_clock::now()+milliseconds(4);while(steady_clock::now()<end)std::atomic_signal_fence(std::memory_order_seq_cst);}
void present_load(){auto end=steady_clock::now()+milliseconds(8);while(steady_clock::now()<end)std::atomic_signal_fence(std::memory_order_seq_cst);}
double bench(bool parallel){
 majiro::OwnerExecutor worker;majiro::render::OrderedPresenter presenter;
 auto begin=steady_clock::now();
 for(int i=0;i<30;++i){
  worker.run([&]{logic_load();worker.post([&]{presenter.submit(present_load);});},
   parallel?std::function<void()>([&]{presenter.drain();}):std::function<void()>{});
  if(!parallel)presenter.drain();
 }presenter.drain();return duration<double,std::milli>(steady_clock::now()-begin).count();
}
int main(){
 majiro::OwnerExecutor worker;majiro::render::OrderedPresenter presenter;majiro::render::FramePublication pool;
 std::vector<int> frames,receipts;uint64_t checks=0;
 for(int batch=0;batch<100;++batch){
  worker.run([&]{for(int n=0;n<100;++n){int id=batch*100+n;
   std::vector<uint8_t> pixels(1024,uint8_t(id));auto frame=pool.transfer(pixels);
   worker.post([&,frame,id]{presenter.submit([&,frame,id]{std::lock_guard lock(frame->mutex);
    check(frame->pixels.size()==1024&&frame->pixels[0]==uint8_t(id));
    check(int(frames.size())==id);frames.push_back(id);});});
   worker.post([&,id]{presenter.acknowledge([&,id]{check(frames.size()>size_t(id));check(int(receipts.size())==id);receipts.push_back(id);});});
  }},[&]{presenter.drain();});
 }presenter.drain();check(frames.size()==10000&&receipts==frames);checks+=20000;
 // Owner callbacks can still return a value while a prior frame presents.
 int result=0;worker.run([&]{result=worker.call([]{return 17;});},[&]{presenter.drain();});check(result==17);++checks;
 // A draw failure cannot send a successful receipt or deadlock the worker.
 bool acknowledged=false,rejected=false;
 presenter.submit([]{throw std::runtime_error("injected present failure");});
 presenter.acknowledge([&]{acknowledged=true;});
 try{worker.run([&]{check(worker.call([]{return 19;})==19);},[&]{presenter.drain();});}catch(...){rejected=true;}
 check(rejected&&!acknowledged);checks+=2;
 presenter.clear();
 std::vector<int> latest;
 presenter.submit_latest([&]{latest.push_back(1);});
 presenter.acknowledge([&]{latest.push_back(3);});
 presenter.submit_latest([&]{latest.push_back(2);});
 presenter.acknowledge([&]{latest.push_back(4);});
 check(latest.empty()&&presenter.coalesced==1&&presenter.drawn==0);
 presenter.drain();check(latest==std::vector<int>({2,3,4}));checks+=2;
 // Prove simultaneous execution without relying on a timing threshold.
 std::atomic<bool> began{false},owner_active{false};bool overlapped=false;
 worker.run([&]{began=true;while(!owner_active.load())std::this_thread::yield();},[&]{
  while(!began.load())std::this_thread::yield();owner_active=true;overlapped=true;
 });check(overlapped);++checks;
 std::cout<<"{\"status\":\"passed\",\"functional_checks\":"<<checks<<",\"frames\":"<<frames.size()
  <<",\"ordered_receipts\":"<<receipts.size()<<",\"actual_overlap_proved\":true,\"samples\":[";
 for(int sample=0;sample<5;++sample){double before,after;
  if(sample%2){after=bench(true);before=bench(false);}else{before=bench(false);after=bench(true);}
  if(sample)std::cout<<",";std::cout<<"{\"before_ms\":"<<before<<",\"after_ms\":"<<after<<"}";
 }std::cout<<"]}";
}
'''


def run():
    folder = archive_dir("present_pipeline")
    source = folder / "present_pipeline.cpp"
    source.write_text(TEST, encoding="ascii")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "present_pipeline.exe"
    try:
        for action, command in (("compile", [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20",
                "/I" + str(ROOT / "player/core"), str(source), "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]),
                ("run", [str(binary)])):
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
            (folder / (action + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(action + " failed: " + str(folder))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False, evidence=str(folder.relative_to(ROOT)),
                      source_sha256={str(path.relative_to(ROOT)): sha256(path) for path in (
                          ROOT / "player/core/owner_executor.hpp", ROOT / "player/core/ordered_presenter.hpp",
                          ROOT / "player/core/frame_publication.hpp", ROOT / "player/android/game_host.cpp")},
                      scope="Production owner executor and ordered mailbox, Windows x64; 30 synthetic ticks with 4ms logic work and 8ms owner work",
                      limits="Scheduling overlap benchmark, not Android GPU/VSync or game FPS; preserves every submitted frame")
        report["before_ms"] = statistics.median(row["before_ms"] for row in report["samples"])
        report["after_ms"] = statistics.median(row["after_ms"] for row in report["samples"])
        report["reduction_pct"] = 100 * (1 - report["after_ms"] / report["before_ms"])
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/present_pipeline_tests.json", report)
        print(json.dumps(report))
        return report
    finally:
        for path in (*folder.glob("*.obj"), binary):
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    run()
