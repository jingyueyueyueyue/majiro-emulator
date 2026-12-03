"""Compile the actual host scheduling function and measure tick delivery latency."""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, timestamp, write_json

BASE = ROOT / "archive/2026-12/20261203_render_followup"


def extract(path):
    text = path.read_text(encoding="utf8")
    start = text.index("void schedule_presentation(")
    return text[start:text.index("\nvoid install_pixels()", start)]


TEST = r'''
#include "owner_executor.hpp"
#include "ordered_presenter.hpp"
#include <iostream>
#include <vector>
#include <algorithm>
void check(bool value){if(!value)throw std::runtime_error("delivery invariant failed");}
NAMESPACES
struct Result{int max_lag=0,lag_sum=0;size_t frames=0,receipts=0;double elapsed_ms=0;bool failure_receipt=false;};
template<class Schedule> Result run(majiro::OwnerExecutor*& executor,majiro::render::OrderedPresenter& presenter,Schedule schedule){
  majiro::OwnerExecutor worker;executor=&worker;
  int tick=0;std::vector<int> frames,receipts;
  Result result;
  const auto start=std::chrono::steady_clock::now();
  for(;tick<1000;++tick){
    const int submitted=tick;
    worker.run([&]{
      schedule([&,submitted]{check(int(frames.size())==submitted);frames.push_back(submitted);
        const int lag=tick-submitted;result.max_lag=std::max(result.max_lag,lag);result.lag_sum+=lag;});
      worker.post([&,submitted]{presenter.acknowledge([&,submitted]{
        check(frames.size()>size_t(submitted));check(int(receipts.size())==submitted);receipts.push_back(submitted);
      });});
    },[&]{presenter.drain();});
  }
  presenter.drain();
  check(frames.size()==1000&&receipts==frames);
  result.frames=frames.size();result.receipts=receipts.size();
  result.elapsed_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
  bool threw=false;
  try{
    worker.run([&]{
      schedule([]{throw std::runtime_error("injected drawing failure");});
      worker.post([&]{presenter.acknowledge([&]{result.failure_receipt=true;});});
    },[&]{presenter.drain();});
    presenter.drain();
  }catch(...){threw=true;}
  check(threw&&!result.failure_receipt);
  // A later queued acknowledgment is also suppressed after failure.
  threw=false;try{presenter.acknowledge([&]{result.failure_receipt=true;});}catch(...){threw=true;}
  check(threw&&!result.failure_receipt);
  presenter.clear();bool recovered=false;
  presenter.submit([]{});presenter.acknowledge([&]{recovered=true;});presenter.drain();check(recovered);
  executor=nullptr;return result;
}
int main(){
#if TEST_BASELINE
  auto before=run(before::logic_executor,before::frame_presenter,before::schedule_presentation);
  check(before.max_lag==1&&before.lag_sum==1000);
#endif
  auto after=run(after::logic_executor,after::frame_presenter,after::schedule_presentation);
  check(after.max_lag==0&&after.lag_sum==0);
  std::cout<<"{\"status\":\"passed\",\"frames_per_variant\":1000,\"ordered_receipts_per_variant\":1000,"
#if TEST_BASELINE
    <<"\"before_max_tick_lag\":"<<before.max_lag<<",\"before_mean_tick_lag\":"<<before.lag_sum/1000.0
    <<",\"before_ms\":"<<before.elapsed_ms<<","
#endif
    <<"\"after_max_tick_lag\":"<<after.max_lag<<",\"after_mean_tick_lag\":"<<after.lag_sum/1000.0
    <<",\"after_ms\":"<<after.elapsed_ms
    <<",\"success_receipts_after_draw_failure\":0,\"explicit_recovery_checked\":true}";
}
'''


def delivery_source(baseline):
    baseline_available = baseline.is_file()
    namespaces = []
    versions = ([("before", baseline)] if baseline_available else []) + [("after", ROOT / "player/android/game_host.cpp")]
    for label, path in versions:
        namespaces.append("namespace " + label + " {\nmajiro::OwnerExecutor* logic_executor=nullptr;\n"
            "majiro::render::OrderedPresenter frame_presenter;bool async_presenter=true;\n" + extract(path) + "\n}\n")
    return "#define TEST_BASELINE " + str(int(baseline_available)) + "\n" + TEST.replace("NAMESPACES", "\n".join(namespaces)), baseline_available


def main():
    folder = BASE / "present_delivery"
    folder.mkdir(parents=True, exist_ok=True)
    text, baseline_available = delivery_source(BASE / "20261203_game_host.before_input.cpp")
    source = folder / "present_delivery.cpp"
    source.write_text(text, encoding="utf8")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "present_delivery.exe"
    try:
        for label, command in (("compile", [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8",
                "/I" + str(ROOT / "player/core"), str(source), "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]),
                ("run", [str(binary)])):
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=90)
            (folder / (label + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(label + " failed: " + str(folder / (label + ".log")))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False, evidence=str(folder.relative_to(ROOT)), baseline_available=baseline_available,
                      scope="actual production schedule_presentation extracted before/after with real OwnerExecutor and OrderedPresenter; one submitted frame per simulated host tick")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/present_delivery.json", report)
        print(json.dumps(report))
    finally:
        for path in (*folder.glob("*.obj"), binary):
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
