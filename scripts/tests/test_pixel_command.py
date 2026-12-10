"""Check production command parsing against iostream behavior and measure both."""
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
#include "pixel_command.hpp"
#include <sstream>
#include <chrono>
#include <iostream>
#include <random>
#include <vector>
#include <limits>
using majiro::pixels::CommandInput;
void check(bool value){if(!value)throw std::runtime_error("command parser mismatch");}
template<class T> void compare(const std::string& text){
 std::istringstream a(text);CommandInput b(text);T x=37,y=37;
 a>>x;b>>y;check(x==y&&a.rdstate()==b.rdstate());
 a.clear();b.clear();std::string ar,br;std::getline(a,ar,'\0');std::getline(b,br,'\0');check(ar==br);
}
template<class T> void compare_sequence(const std::string& text,bool skip){
 std::istringstream a(text);CommandInput b(text);
 if(!skip){a>>std::noskipws;b>>std::noskipws;}
 for(int step=0;step<5;++step){
  T x=37,y=37;a>>x;b>>y;check(x==y&&a.rdstate()==b.rdstate());
  if(!a){a.clear();b.clear();}
  check(a.peek()==b.peek()&&a.rdstate()==b.rdstate());
  char ac=0,bc=0;a.get(ac);b.get(bc);check(ac==bc&&a.rdstate()==b.rdstate());
 }
}
template<class Input> uint64_t parse(const std::string& text){
 Input input(text);std::string op;int a,b,c,d,e,f,g,h;unsigned color;
 input>>op>>a>>b>>c>>d>>e>>f>>g>>h>>color;
 check(bool(input));return uint64_t(int64_t(a)+b+c+d+e+f+g+h)+color+op.size();
}
template<class Input> std::pair<double,uint64_t> measure(const std::vector<std::string>& commands){
 uint64_t sum=0;auto began=std::chrono::steady_clock::now();
 for(int i=0;i<200000;++i)sum+=parse<Input>(commands[size_t(i)%commands.size()]);
 return {std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count(),sum};
}
int main(){
 std::vector<std::string> cases={""," ","+","-","++1","+-1","-+1","123x","-1","+123",
  "2147483647","2147483648","-2147483648","-2147483649","4294967295","4294967296",
  "9223372036854775807","9223372036854775808","-9223372036854775808","18446744073709551615",
  "18446744073709551616","00021","0x10","\t-23\nrest","3.14","nan","1e3"};
 std::mt19937 random(217);for(int i=0;i<10000;++i)cases.push_back(std::to_string(int(random()))+" tail");
 for(const auto& text:cases){compare<int>(text);compare<unsigned>(text);compare<long long>(text);compare<unsigned long long>(text);}
 const std::string alphabet="+-0123456789abcdef.x \t\r\n\v\f";
 std::vector<std::string> syntax={"42\r\n","+42\n\n",std::string("12\0 34",6),std::string("\0-3",3)};
 for(int i=0;i<3000;++i){std::string text;for(unsigned n=random()%64;n;--n)text+=alphabet[random()%alphabet.size()];syntax.push_back(text);}
 for(const auto& text:syntax){
  compare<long>(text);compare<unsigned long>(text);
  compare_sequence<int>(text,true);compare_sequence<unsigned>(text,true);
  compare_sequence<long long>(text,false);compare_sequence<unsigned long long>(text,false);
 }
 {std::string text="text 24 2.5 -1.25e2\nface with spaces\nmessage\nrest";
  std::istringstream a(text);CommandInput b(text);std::string ao,bo,al,bl;int ai,bi;double ax,bx,ay,by;
  a>>ao>>ai>>ax>>ay;b>>bo>>bi>>bx>>by;check(ao==bo&&ai==bi&&ax==bx&&ay==by);
  while(std::getline(a,al)){check(bool(std::getline(b,bl))&&al==bl);}check(!std::getline(b,bl));}
 {std::string text="  42\npath with spaces\nrows";CommandInput b(text);int value;b>>value;
  std::string path;std::getline(b>>std::ws,path);check(value==42&&path=="path with spaces");}
 {std::string text="ff";CommandInput b(text);unsigned x=0;b>>std::hex>>x;check(x==255);}
 std::vector<std::string> commands;for(int i=0;i<64;++i)commands.push_back(
  "copy "+std::to_string(i)+" 0 0 1920 1080 1 -42 37 4294967295");
 measure<std::istringstream>(commands);measure<CommandInput>(commands);
 std::cout<<"{\"status\":\"passed\",\"integer_cases\":"<<cases.size()*4<<",\"sequential_syntax_cases\":"<<syntax.size()*6<<",\"iterations\":200000,\"samples\":[";
 for(int i=0;i<7;++i){std::pair<double,uint64_t> old,now;
  if(i%2){now=measure<CommandInput>(commands);old=measure<std::istringstream>(commands);}
  else{old=measure<std::istringstream>(commands);now=measure<CommandInput>(commands);}
  check(old.second==now.second);if(i)std::cout<<",";
  std::cout<<"{\"before_ms\":"<<old.first<<",\"after_ms\":"<<now.first<<",\"checksum\":\""<<now.second<<"\"}";
 }std::cout<<"]}";
}
'''


def run():
    folder = archive_dir("pixel_command")
    source = folder / "pixel_command.cpp"
    source.write_text(TEST, encoding="ascii")
    environment = msvc_environment()
    compiler = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"
    binary = folder / "pixel_command.exe"
    try:
        for action, command in (("compile", [str(compiler), "/nologo", "/O2", "/EHsc", "/std:c++17",
                "/I" + str(ROOT / "player/core"), str(source), "/Fo" + str(folder) + os.sep, "/Fe" + str(binary)]),
                ("run", [str(binary)])):
            result = subprocess.run(command, cwd=folder, env=environment, capture_output=True, timeout=120)
            (folder / (action + ".log")).write_bytes(result.stdout + result.stderr)
            if result.returncode:
                raise RuntimeError(action + " failed: " + str(folder))
        report = json.loads(result.stdout)
        report.update(timestamp=timestamp(), device_accessed=False, evidence=str(folder.relative_to(ROOT)),
                      source_sha256=sha256(ROOT / "player/core/pixel_command.hpp"),
                      scope="Production integer command parser vs standard istringstream; desktop CPU, not game FPS")
        report["before_ms"] = statistics.median(row["before_ms"] for row in report["samples"])
        report["after_ms"] = statistics.median(row["after_ms"] for row in report["samples"])
        report["reduction_pct"] = 100 * (1 - report["after_ms"] / report["before_ms"])
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/pixel_command_tests.json", report)
        print(json.dumps({key: report[key] for key in ("status", "integer_cases", "before_ms", "after_ms", "reduction_pct")}))
        return report
    finally:
        for suffix in ("*.obj", "*.exe"):
            for path in folder.glob(suffix):
                path.unlink()


if __name__ == "__main__":
    run()
