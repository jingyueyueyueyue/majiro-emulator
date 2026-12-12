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
#include <cstdlib>
#include <future>
#include <iostream>
#include <new>
#include <vector>
using namespace std::chrono;
// Count ordinary C++ allocations on the producer only, outside tick setup.
static thread_local uint64_t allocations=0;
void* operator new(size_t bytes){
 ++allocations;
 if(void* p=std::malloc(bytes?bytes:1))return p;
 throw std::bad_alloc();
}
void operator delete(void* p)noexcept{std::free(p);}
void operator delete(void* p,size_t)noexcept{std::free(p);}
void check(bool value){if(!value)throw std::runtime_error("present pipeline invariant failed");}
void check_executor(majiro::OwnerExecutor& worker){
 bool rejected=false;
 try{worker.run({});}catch(const std::invalid_argument&){rejected=true;}
 check(rejected);
 std::vector<int> order;
 std::promise<void> full,third;
 auto queued=full.get_future(),accepted=third.get_future();
 worker.run([&]{
  worker.post([&]{order.push_back(1);});
  worker.post([&]{order.push_back(2);});
  full.set_value();
  worker.post([&]{order.push_back(3);});
  third.set_value();
  worker.call([&]{
   check(worker.is_owner());
   order.push_back(4);
   worker.post([&]{order.push_back(5);});
   check(worker.call([&]{order.push_back(6);return 42;})==42);
   bool nested=false;
   try{worker.run([]{});}catch(const std::runtime_error&){nested=true;}
   check(nested);
  });
  check(order==std::vector<int>({1,2,3,4,5,6}));
 },[&]{
  check(queued.wait_for(seconds(5))==std::future_status::ready);
  check(accepted.wait_for(milliseconds(10))==std::future_status::timeout);
 });
 int target=0;
 worker.run([&]{
  worker.call([&]()->int&{return target;})=31;
  auto result=worker.call([value=std::make_unique<int>(72)]()mutable{return std::move(value);});
  check(target==31&&result&&*result==72);
  bool caught=false;
  try{worker.call([]()->int{throw std::logic_error("request");});}
  catch(const std::logic_error& error){caught=std::string(error.what())=="request";}
  check(caught&&worker.call([]{return 47;})==47);
 });
 bool escaped=false;
 try{worker.run([&]{worker.call([]{throw std::range_error("sync");});});}
 catch(const std::range_error&){escaped=true;}
 check(escaped);
 bool first=false,serviced=false;
 try{
  worker.run([&]{
   worker.post([]{throw std::logic_error("first");});
   worker.call([&]{serviced=true;});
   throw std::runtime_error("later");
  });
 }catch(const std::logic_error& error){first=std::string(error.what())=="first";}
 check(first&&serviced);
 // A failed tick must drain its last async task before returning to the owner.
 bool drained=false,failed=false;
 try{worker.run([&]{worker.post([&]{drained=true;});throw std::runtime_error("worker");});}
 catch(const std::runtime_error&){failed=true;}
 check(drained&&failed);
 for(int pass=0;pass<4;++pass){
  majiro::OwnerExecutor session;
  session.run([&]{check(session.call([&]{return pass;})==pass);});
 }
}

// Keep the original packaged-task handoff on the same queue and threads.
template<class F> auto packaged_call(majiro::OwnerExecutor& worker,F function)->decltype(function()){
 auto task=std::make_shared<std::packaged_task<decltype(function())()>>(std::move(function));
 auto result=task->get_future();
 worker.post([task]{(*task)();});
 const auto started=worker.micros();
 struct Wait{
  majiro::OwnerExecutor& worker;
  uint64_t started;
  ~Wait(){worker.wait_us+=worker.micros()-started;}
 } wait{worker,started};
 return result.get();
}
struct CallSample{uint64_t allocations;double ns;};
constexpr int pairs=512;
CallSample measure_calls(majiro::OwnerExecutor& worker,bool packaged){
 CallSample sample{};
 worker.run([&]{
  int count=0,sum=0;
  const auto before=allocations;
  const auto started=steady_clock::now();
  for(int n=0;n<pairs;++n){
   auto increment=[&]{++count;};
   auto value=[&]{return count;};
   if(packaged){
    packaged_call(worker,increment);
    sum+=packaged_call(worker,value);
   }else{
    worker.call(increment);
    sum+=worker.call(value);
   }
  }
  sample.ns=duration<double,std::nano>(steady_clock::now()-started).count()/(2*pairs);
  sample.allocations=allocations-before;
  check(count==pairs&&sum==pairs*(pairs+1)/2);
 });
 return sample;
}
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
 check_executor(worker);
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
 // A long burst retains each receipt in order but draws only its final frame.
 presenter.clear();latest.clear();
 for(int i=0;i<64;++i){
  presenter.submit_latest([&,i]{latest.push_back(1000+i);});
  presenter.acknowledge([&,i]{latest.push_back(i);});
 }
 check(latest.empty()&&presenter.coalesced==63);
 presenter.drain();
 check(latest.size()==65&&latest[0]==1063&&presenter.drawn==1);
 for(int i=0;i<64;++i)check(latest[i+1]==i);
 checks+=66;
 // Clear drops both the inline receipt and any following receipts.
 presenter.submit_latest([&]{latest.clear();});
 presenter.acknowledge([&]{latest.clear();});
 presenter.acknowledge([&]{latest.clear();});
 presenter.clear();presenter.submit([]{});presenter.drain();
 check(latest.size()==65);++checks;
 // Prove simultaneous execution without relying on a timing threshold.
 std::atomic<bool> began{false},owner_active{false};bool overlapped=false;
 worker.run([&]{began=true;while(!owner_active.load())std::this_thread::yield();},[&]{
  while(!began.load())std::this_thread::yield();owner_active=true;overlapped=true;
 });check(overlapped);++checks;
 std::cout<<"{\"status\":\"passed\",\"functional_checks\":"<<checks<<",\"frames\":"<<frames.size()
  <<",\"ordered_receipts\":"<<receipts.size()<<",\"actual_overlap_proved\":true,\"calls_per_sample\":"<<2*pairs
  <<",\"call_samples\":[";
 measure_calls(worker,true);measure_calls(worker,false);
 for(int i=0;i<6;++i){
  CallSample before,after;
  if(i%2){after=measure_calls(worker,false);before=measure_calls(worker,true);}
  else{before=measure_calls(worker,true);after=measure_calls(worker,false);}
  if(i)std::cout<<",";
  std::cout<<"{\"before_allocations\":"<<before.allocations<<",\"after_allocations\":"<<after.allocations
   <<",\"before_ns\":"<<before.ns<<",\"after_ns\":"<<after.ns<<"}";
 }
 std::cout<<"],\"samples\":[";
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
                      scope="Windows x64 owner executor and ordered mailbox. Mixed void/value calls compare the former packaged-task handoff with stack requests on the same queue. Scheduling samples use 30 synthetic ticks with 4ms logic work and 8ms owner work.",
                      limits="Counts producer-side operator new calls after warm-up. Handoff timing includes scheduling noise. Android JNI, GPU and VSync costs require device measurements. Explicit submissions stay ordered. Ordinary updates can coalesce and deliver all receipts after the replacement draw.")
        samples = report["call_samples"]
        assert len(samples) == 6 and all(row["before_allocations"] >= report["calls_per_sample"]
                                         and row["after_allocations"] < row["before_allocations"] for row in samples)
        report["call_medians"] = {key: statistics.median(row[key] for row in samples) for key in samples[0]}
        medians = report["call_medians"]
        report["call_ns_reduction_pct"] = 100 * (1 - medians["after_ns"] / medians["before_ns"])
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
