"""Execute production JNI movie command routing without a device or decoder."""
from pathlib import Path
import json
import subprocess
import sys

from test_audio_preparation_cleanup import method
sys.path[:0]=[str(Path(__file__).resolve().parents[1]/"convert"),
             str(Path(__file__).resolve().parents[1]/"build")]
from port_common import ROOT,archive_dir,sha256,timestamp,write_json
from build_player_core import msvc_environment


def main():
    folder=archive_dir("host_movie_detach")
    production=ROOT/"player/android/game_host.cpp"
    production_hash=sha256(production)
    host=production.read_text("utf8")
    body="\n".join(method(host,signature) for signature in (
        "int movie(lua_State* state)", "void publish_scene_revision(", "bool update_client_dimensions("))
    source=r"""
#include <atomic>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <stdexcept>
#include <vector>
using jlong=long long;
struct SDL_FRect{float x,y,w,h;};
struct lua_State{
 std::string action;std::map<std::string,double> numbers;double result=0;
};
std::string argument(lua_State*s,int){return s->action;}
std::string field(lua_State*,int,const char*){return "fixture.avi";}
double numeric(lua_State*s,int,const char*k,double fallback=0){
 auto found=s->numbers.find(k);return found==s->numbers.end()?fallback:found->second;}
bool boolean(lua_State*,int,const char*){return false;}
void lua_pushnumber(lua_State*s,double value){s->result=value;}
void need(bool good,const char*why){if(!good)throw std::runtime_error(why);}
int movie_page=0,movie_sequence=-1,screen_width=800,screen_height=600;
bool movie_texture_mode=false,movie_surface_active=false,movie_clear_background=false,fail_stop=false;
std::atomic<bool> movie_shared_surface{false};
int movie_shared_generation=0,movie_status_result=1;
uint64_t shared_scene_epoch=0;
bool shared_scene_is_cpu=false;
bool psp_display_owned(){return false;}
enum SDL_RendererLogicalPresentation{SDL_LOGICAL_PRESENTATION_DISABLED,SDL_LOGICAL_PRESENTATION_LETTERBOX};
int renderer=0;
const char* SDL_GetError(){return "logical size";}
bool SDL_GetRenderLogicalPresentation(int,int* w,int* h,SDL_RendererLogicalPresentation* mode){
 *w=800;*h=600;*mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;return true;
}
bool SDL_SetRenderLogicalPresentation(int,int,int,SDL_RendererLogicalPresentation){return true;}
struct{unsigned width=0,height=0;std::vector<int>rgba;}movie_rgba;
struct{
 struct{int invalidations=0;void invalidate(){++invalidations;}}movie;
 int redraws=0;
 void redraw(){++redraws;}
}presentation;
SDL_FRect movie_rect;
std::vector<std::string>calls;
struct Refresh{bool shared;int generation;uint64_t epoch;int invalidations,redraws;};
std::vector<Refresh>refreshes;
std::vector<std::string>cases;
int checks=0;
void check(bool good,const char*why){++checks;if(!good)throw std::runtime_error(why);}
namespace majiro::pixels{std::string command(const std::string&request){calls.push_back(request);return "OK";}}
int movie_command(const std::string&op,const std::string&,int,bool,jlong,jlong){
 calls.push_back("java:"+op);if(op=="stop"&&fail_stop)throw std::runtime_error("decoder cleanup failed");
 return op=="stop"||op=="texture_stop"?0:op=="status"?movie_status_result:1;
}
int movie_restore_command(const std::string&op,const std::string&path,int volume,bool loop,
                          jlong from,jlong to,jlong position){
 calls.push_back("seek:"+std::to_string(position));
 return movie_command(op,path,volume,loop,from,to);
}
void refresh_movie_frame(){
 calls.push_back("frame");refreshes.push_back({movie_shared_surface.load(),movie_shared_generation,
   shared_scene_epoch,presentation.movie.invalidations,presentation.redraws});
}
// METHOD
void active(lua_State& state){
 state={};fail_stop=false;movie_status_result=1;screen_width=800;screen_height=600;
 movie_page=55;movie_sequence=7;movie_texture_mode=true;movie_surface_active=false;
 movie_clear_background=false;movie_shared_surface=true;movie_shared_generation=11;shared_scene_epoch=99;
 movie_rgba.width=2;movie_rgba.height=2;movie_rgba.rgba={77};movie_rect={2,3,4,5};
 presentation.movie.invalidations=0;presentation.redraws=0;calls.clear();refreshes.clear();
}
int main(){try{
 lua_State state;active(state);state.action="checkpoint_detach";movie(&state);
 check(calls==std::vector<std::string>{"java:stop"},"detach stops decoder without releasing checkpoint-owned page");
 check(movie_page==0&&!movie_texture_mode&&!movie_surface_active&&movie_rgba.rgba.empty(),"detach clears active host state");
 check(presentation.movie.invalidations==1&&presentation.redraws==1,"successful detach invalidates movie and requests scene redraw");
 check(state.result==0&&refreshes.empty(),"detach returns decoder result without refreshing a detached stream");
 cases.push_back("transactional_detach");
 state.action="texture_play";state.numbers["page_hint"]=55;calls.clear();movie(&state);
 check(calls==std::vector<std::string>({"java:texture_play","frame"}),"texture restart routes to decoder and refresh");
 check(movie_page==55&&movie_texture_mode&&!movie_surface_active,"restart adopts reserved texture page");
 check(!movie_shared_surface&&movie_shared_generation==0&&shared_scene_epoch==100,"restart clears old shared generation");
 check(refreshes.size()==1&&!refreshes[0].shared&&refreshes[0].generation==0&&refreshes[0].epoch==100,
       "shared ownership resets before decoder frame refresh");
 check(presentation.movie.invalidations==2&&presentation.redraws==2,"restart invalidates cached movie and scene layout");
 cases.push_back("texture_restart");
 state.numbers["resume_position_ms"]=375;calls.clear();movie(&state);
 check(calls==std::vector<std::string>({"release 55","seek:375","java:texture_play","frame"}),"resumed texture playback releases old page then restores position");
 check(movie_page==55&&shared_scene_epoch==101&&presentation.redraws==3,"resume retains page identity and invalidates scene");
 cases.push_back("texture_resume_position");
 active(state);state.action="texture_stop";movie(&state);
 check(calls==std::vector<std::string>({"java:texture_stop","release 55"}),"normal texture stop releases page after decoder stop");
 check(movie_page==0&&!movie_texture_mode&&movie_rgba.rgba.empty(),"texture stop clears old texture state");
 check(presentation.movie.invalidations==1&&presentation.redraws==1,"normal stop requests a scene redraw");
 cases.push_back("texture_stop");
 active(state);state.action="checkpoint_detach";fail_stop=true;bool rejected=false;
 try{movie(&state);}catch(const std::runtime_error& error){rejected=std::string(error.what())=="decoder cleanup failed";}
 check(rejected,"decoder detach failure propagates");
 check(movie_page==55&&movie_texture_mode&&!movie_surface_active&&movie_sequence==7&&movie_rgba.rgba==std::vector<int>{77},
       "failed detach preserves old page and host content");
 check(calls==std::vector<std::string>{"java:stop"}&&refreshes.empty(),"failed detach does not release or refresh a page");
 check(presentation.movie.invalidations==0&&presentation.redraws==0,"failed detach does not announce a completed layout change");
 check(movie_shared_surface&&movie_shared_generation==11&&shared_scene_epoch==99,"failed detach preserves shared ownership metadata");
 cases.push_back("detach_cleanup_exception");
 for(const std::string action:{"play","play_repeat","play_fromto"}){
  active(state);state.action=action;state.numbers={{"clear",0},{"x",13},{"y",17},{"width",320},{"height",180}};
  movie(&state);
  check(calls==std::vector<std::string>({"release 55","java:"+action,"frame"}),"surface playback releases old texture before opening decoder");
  check(movie_page==0&&!movie_texture_mode&&movie_surface_active&&!movie_clear_background,"surface playback keeps scene in clear=0 mode");
  check(movie_rect.x==13&&movie_rect.y==17&&movie_rect.w==320&&movie_rect.h==180,"surface playback preserves requested rectangle");
  check(movie_sequence==-1&&movie_rgba.rgba.empty()&&!movie_shared_surface&&movie_shared_generation==0&&shared_scene_epoch==100,
        "surface playback discards prior movie generation");
  check(refreshes.size()==1&&refreshes[0].invalidations==1&&refreshes[0].redraws==1&&!refreshes[0].shared,
        "surface playback invalidates layout before refreshing decoder pixels");
  cases.push_back("surface_"+action);
 }
 active(state);movie_page=0;movie_texture_mode=false;movie_surface_active=true;movie_status_result=0;
 state.action="status";movie(&state);
 check(state.result==0&&!movie_surface_active&&presentation.redraws==1,"completed surface status requests scene restoration");
 check(calls==std::vector<std::string>{"java:status"}&&presentation.movie.invalidations==0,"status does not release or replace scene content");
 movie(&state);check(presentation.redraws==1,"repeated completed status avoids redundant redraw invalidation");
 cases.push_back("surface_status_completed");
 active(state);movie_page=0;movie_texture_mode=false;movie_surface_active=true;
 state.action="status";movie(&state);
 check(state.result==1&&movie_surface_active&&presentation.redraws==0,"active surface status preserves scene layout");
 check(refreshes.empty()&&presentation.movie.invalidations==0,"active status is metadata-only");
 cases.push_back("surface_status_active");
 active(state);state.action="texture_width";movie(&state);check(state.result==2,"width query returns retained decoder dimensions");
 state.action="texture_height";movie(&state);check(state.result==2,"height query returns retained decoder dimensions");
 check(calls.empty()&&presentation.redraws==0&&presentation.movie.invalidations==0,"dimension queries do not mutate presentation");
 cases.push_back("texture_dimension_queries");
 active(state);state.action="texture";movie(&state);
 check(state.result==55&&calls==std::vector<std::string>({"java:status","frame"}),"active texture query refreshes and returns reserved page");
 movie_status_result=0;calls.clear();refreshes.clear();movie(&state);
 check(state.result==0&&calls==std::vector<std::string>{"java:status"}&&refreshes.empty(),"inactive texture query returns no page without refresh");
 check(presentation.redraws==0&&presentation.movie.invalidations==0,"texture query does not request layout invalidation");
 cases.push_back("texture_lookup");
 active(state);state.action="play";movie(&state);movie_shared_surface=true;
 const auto started=shared_scene_epoch;
 publish_scene_revision(false,true);
 check(started==100&&shared_scene_epoch==started,"first movie redraw lost");
 publish_scene_revision(true,true);
 check(shared_scene_is_cpu&&shared_scene_epoch==started,"hidden CPU update forced a swap");
 publish_scene_revision(false,false);
 check(!shared_scene_is_cpu&&shared_scene_epoch==started+1,"explicit hidden draw lost its boundary");
 check(update_client_dimensions(1024,576),"resize should invalidate the movie output");
 publish_scene_revision(false,true);
 check(shared_scene_epoch==started+2,"hidden scene suppressed a resize");
 movie_clear_background=false;publish_scene_revision(false,true);
 check(shared_scene_epoch==started+3,"visible overlay ignored the new background");
 cases.push_back("shared_movie_background_boundaries");
 std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<",\"cases\":[";
 for(size_t i=0;i<cases.size();++i){if(i)std::cout<<",";std::cout<<"\""<<cases[i]<<"\"";}
 std::cout<<"]}";
 return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<"\n";return 1;}}
"""
    file=folder/"20261111_movie_detach.cpp"
    file.write_text(source.replace("// METHOD",body),encoding="utf8")
    env=msvc_environment()
    compiler=Path(env["VCTOOLSINSTALLDIR"])/"bin/Hostx64/x64/cl.exe"
    executable=folder/"20261111_movie_detach.exe"
    report={"status":"running","timestamp":timestamp(),"checks":0,
        "source_sha256":production_hash,"test_sha256":sha256(Path(__file__)),"device_accessed":False,
        "evidence":str(folder.relative_to(ROOT)),
        "scope":"actual production movie() body: detach/restart ownership, shared generation reset, redraw ordering, completion and queries",
        "limits":"Fake JNI/decoder metadata; real pixels and Android surface visibility are outside this fixture."}
    write_json(ROOT/"reports/host_movie_detach_tests.json",report)
    try:
        for name,command in(
            ("compile",[str(compiler),"/nologo","/O2","/MT","/std:c++20","/EHsc","/utf-8",str(file),
                        "/Fe:"+str(executable),"/Fo:"+str(folder/"20261111_movie_detach.obj")]),
            ("run",[str(executable)])):
            result=subprocess.run(command,cwd=folder,env=env,capture_output=True,timeout=45)
            (folder/("20261111_"+name+".txt")).write_bytes(result.stdout+result.stderr)
            assert result.returncode==0,result.stdout.decode("utf8","replace")+result.stderr.decode("utf8","replace")
        report.update(json.loads(result.stdout))
        assert sha256(production)==production_hash,"production host changed during verification"
        report["source_changed"]=False
    except Exception as error:
        report.update(status="failed",error=str(error))
        write_json(folder/"20261111_movie_detach.json",report)
        write_json(ROOT/"reports/host_movie_detach_tests.json",report)
        raise
    finally:
        for pattern in("*.exe","*.obj","*.pdb","*.ilk"):
            for path in folder.glob(pattern):
                assert path.resolve().is_relative_to(folder.resolve())
                path.unlink()
    report["build_artifacts_removed"]=True
    write_json(folder/"20261111_movie_detach.json",report)
    write_json(ROOT/"reports/host_movie_detach_tests.json",report)
    print(json.dumps(report,ensure_ascii=True,indent=2))
    return report


if __name__=="__main__":
    main()
