"""Compare compact checkpoint literals with the original exporter and old saves."""
from pathlib import Path
import json
import os
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / part) for part in ("build", "convert")]
from build_player_core import msvc_environment
from port_common import ROOT, archive_dir, sha256, timestamp, write_json

TEST = r'''
#include "page_checkpoint.hpp"
#include "baseline_checkpoint.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <map>
#include <random>
#include <vector>
struct Page {
 int w=1,h=1,depth=32,drawmode=0,antidata=0;
 bool owns_alpha=false,release_requested=false,alpha=true;
 std::array<uint32_t,256> palette{};
 std::vector<uint8_t> rgba;
};
using Pages=std::map<int,Page>;
void check(bool value){if(!value)throw std::runtime_error("checkpoint differential mismatch");}
size_t checks=0;
void restore(Page& page,const std::string& encoded,bool old){
 check(encoded.substr(0,3)=="OK\n");size_t at=3;
 while(at<encoded.size()){
  size_t end=encoded.find('\n',at);check(end!=std::string::npos);
  size_t count=std::stoul(encoded.substr(at,end-at));at=end+1;
  check(count<=encoded.size()-at);std::istringstream input(encoded.substr(at,count));at+=count;
  std::string op,data;int id;size_t offset;input>>op>>id;
  if(op!="page_pixels")continue;
  input>>offset>>data;check(bool(input));
  if(old)baseline_checkpoint::restore_pixels(page,offset,data);
  else majiro::checkpoint::restore_pixels(page,offset,data);
 }
}
void compare(const Page& page){
 Pages pages{{17,page}};auto old=baseline_checkpoint::export_pages(pages),now=majiro::checkpoint::export_pages(pages);
 Page a=page,b=page,c=page;std::fill(a.rgba.begin(),a.rgba.end(),0);
 b.rgba=a.rgba;c.rgba=a.rgba;restore(a,old,true);restore(b,old,false);restore(c,now,false);
 check(a.rgba==page.rgba&&b.rgba==a.rgba&&c.rgba==a.rgba);++checks;
}
template<class F> double measure(F function){
 std::vector<double> samples;
 for(int i=0;i<7;++i){auto begin=std::chrono::steady_clock::now();size_t size=0;
  for(int n=0;n<3;++n)size+=function().size();check(size>0);
  samples.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count()/3);
 }std::sort(samples.begin(),samples.end());return samples[3];
}
int main(){
 std::mt19937 random(1067);
 for(int n=1;n<=8195;++n){Page p;p.rgba.resize(size_t(n)*4);
  for(auto& c:p.rgba)c=uint8_t(random());
  if(n%7==0)for(size_t i=12;i+32<p.rgba.size();i+=32)std::fill_n(p.rgba.begin()+i,16,uint8_t(i));
  compare(p);
 }
 Page page;page.rgba.resize(4096*4,0);
 std::vector<std::string> bad={"B0:","B4097:","B1:","B1:AAAAAAAA","B1:AAAAAA=A","B1:AAAAAB==",
  "B1:AAAAAA==!","B2:AAAAAAAAAAA=","B2:AAAAAAAAAAB=","B2:AAAAAAAAAAA?","B1:AAAA A==",
  "B1:????????","B1:AAAAAA===","B1:AAAAAA==R4096:00000000","L0:","R4097:00000000"};
 // B2 with a canonical 12-character base64 block is valid.
 bad.erase(std::find(bad.begin(),bad.end(),"B2:AAAAAAAAAAA="));
 for(const auto& text:bad){bool rejected=false;try{majiro::checkpoint::restore_pixels(page,0,text);}catch(...){rejected=true;}
  check(rejected);++checks;
 }
 for(int n=1;n<=4096;++n){Page p;p.rgba.resize(size_t(n)*4,37);compare(p);}
 std::cout<<"{\"status\":\"passed\",\"functional_checks\":"<<checks<<",\"rows\":[";
 for(int profile=0;profile<3;++profile){
  Page p;p.w=1280;p.h=720;p.rgba.resize(size_t(p.w)*p.h*4);
  for(auto& value:p.rgba)value=profile==0?0:uint8_t(random());
  if(profile==2)for(size_t i=0;i<p.rgba.size();i+=128)std::fill_n(p.rgba.begin()+i,64,255);
  compare(p);Pages pages{{17,p}};
  auto old=baseline_checkpoint::export_pages(pages),now=majiro::checkpoint::export_pages(pages);
  auto before=measure([&]{return baseline_checkpoint::export_pages(pages);});
  auto after=measure([&]{return majiro::checkpoint::export_pages(pages);});
  auto decode=[&](const std::string& encoded,bool legacy){Page target=p;restore(target,encoded,legacy);check(target.rgba==p.rgba);return encoded;};
  auto before_decode=measure([&]{return decode(old,true);}),after_decode=measure([&]{return decode(now,false);});
  if(profile)std::cout<<",";
  std::cout<<"{\"case\":\""<<(profile==0?"clear":profile==1?"random_rgba":"mixed")<<"\",\"before_bytes\":"<<old.size()<<",\"after_bytes\":"<<now.size()
   <<",\"before_encode_ms\":"<<before<<",\"after_encode_ms\":"<<after<<",\"before_decode_ms\":"<<before_decode<<",\"after_decode_ms\":"<<after_decode<<"}";
 }std::cout<<"]}";
}
'''


def run():
    folder = archive_dir("page_checkpoint_encoding")
    header = ROOT / "player/core/page_checkpoint.hpp"
    baseline = ROOT / "archive/2026-12/20261203_performance_p0/before_checkpoint/player/core/page_checkpoint.hpp"
    if not baseline.is_file():
        raise FileNotFoundError("archived pre-change checkpoint exporter required for A/B")
    (folder / "baseline_checkpoint.hpp").write_text(
        baseline.read_text(encoding="utf8").replace("namespace majiro::checkpoint", "namespace baseline_checkpoint"), encoding="utf8")
    source = folder / "checkpoint_encoding.cpp"
    source.write_text(TEST, encoding="ascii")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "checkpoint_encoding.exe"
    try:
        for action, command in (("compile", [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++17",
                "/I" + str(ROOT / "player/core"), str(source), "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]),
                ("run", [str(binary)])):
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=180)
            (folder / (action + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(action + " failed: " + str(folder))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False, evidence=str(folder.relative_to(ROOT)),
                      source_sha256=sha256(header), baseline_sha256=sha256(baseline),
                      scope="Production RGBA checkpoint codec, Windows x64 /O2; legacy save imports and exact byte comparisons",
                      limits="Compact base64 literal blocks plus existing RLE, not LZ4/Zstd; excludes whole-save Lua encoding and storage I/O")
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/page_checkpoint_encoding_tests.json", report)
        print(json.dumps(report))
        return report
    finally:
        for path in (*folder.glob("*.obj"), binary):
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    run()
