"""Compare the production SDL dispatch before/after with native tablet events."""
from pathlib import Path
import ast
import json
import re
import subprocess
import sys

sys.path[:0]=[str(Path(__file__).resolve().parents[1]/name) for name in ("build","convert")]
from build_player_core import msvc_environment
from port_common import ROOT, timestamp, write_json

MAIN=r'''
int main(){
 int finger_clicks=0,pen_clicks=0,blackbar_clicks=0,synthetic_clicks=0,mouse_clicks=0;
 int secondary_clicks=0,owner_motion_errors=0,focus_stuck=0;
 auto reset=[](){direct_pointer.cancel();held=buttons=input_activity=0;x=y=100;paused=false;psp_input_focused=true;};
 auto send=[](SDL_Event e){buttons=input_activity=0;queue={e};process();};
 for(int n=0;n<500;++n){
  reset();auto finger=event(SDL_EVENT_FINGER_DOWN);finger.tfinger={120.25f,130.5f,10,1,1};send(finger);
  finger_clicks+=(buttons&1)!=0;
  finger.tfinger.fingerID=2;finger.tfinger.x=300;send(finger);secondary_clicks+=(buttons&1)!=0;
  finger.type=SDL_EVENT_FINGER_MOTION;finger.tfinger.fingerID=1;finger.tfinger.x=125.25f;send(finger);
  if(direct_pointer.active()&&(x!=125.25f||y!=130.5f))++owner_motion_errors;
  send(event(SDL_EVENT_WINDOW_FOCUS_LOST));focus_stuck+=direct_pointer.active();
  reset();auto pen=event(SDL_EVENT_PEN_DOWN);pen.ptouch={220.25f,230.5f,7,1};send(pen);
  pen_clicks+=(buttons&1)!=0;pen.type=SDL_EVENT_PEN_UP;send(pen);focus_stuck+=direct_pointer.active();
  reset();auto mouse=event(SDL_EVENT_MOUSE_BUTTON_DOWN);mouse.button={-1,100,SDL_BUTTON_LEFT,0};send(mouse);
  blackbar_clicks+=(buttons&1)!=0;
  reset();mouse.button={100,100,SDL_BUTTON_LEFT,SDL_TOUCH_MOUSEID};send(mouse);synthetic_clicks+=(buttons&1)!=0;
  reset();mouse.button.which=0;send(mouse);mouse_clicks+=(buttons&1)!=0;
 }
 std::cout<<"{\"events_per_case\":500,\"native_finger_clicks\":"<<finger_clicks
  <<",\"native_pen_clicks\":"<<pen_clicks<<",\"blackbar_clicks\":"<<blackbar_clicks
  <<",\"synthetic_mouse_clicks\":"<<synthetic_clicks<<",\"physical_mouse_clicks\":"<<mouse_clicks
  <<",\"secondary_finger_clicks\":"<<secondary_clicks<<",\"owner_motion_errors\":"<<owner_motion_errors
  <<",\"focus_or_pen_up_stuck_contacts\":"<<focus_stuck<<"}";
}
'''

def main():
    target_dir=ROOT/"archive/2026-12/20261203_render_followup/tablet_input"
    target_dir.mkdir(parents=True,exist_ok=True)
    tree=ast.parse((ROOT/"scripts/analysis/test_emulator_sdl_input.py").read_text("utf8"))
    run=next(node for node in tree.body if isinstance(node,ast.FunctionDef) and node.name=="run")
    stub=next(ast.literal_eval(node.value) for node in ast.walk(run) if isinstance(node,ast.Assign)
              and any(isinstance(t,ast.Name) and t.id=="stub" for t in node.targets))
    stub=stub[:stub.index("int main(){")]+MAIN
    env=msvc_environment()
    compiler=Path(env["VCTOOLSINSTALLDIR"])/"bin/Hostx64/x64/cl.exe"
    result={"timestamp":timestamp(),"device_accessed":False,"workload":"Same extracted production SDL dispatch, 500 events per case; coordinates already converted to logical pixels"}
    for side,path in (("before",ROOT/"archive/2026-12/20261203_render_followup/20261203_game_host.before_input.cpp"),
                      ("after",ROOT/"player/android/game_host.cpp")):
        if side=="before" and not path.exists():
            result[side]={"available":False,"reason":"Historical baseline is optional for a fresh checkout"};continue
        host=path.read_text("utf8");start=host.index("            while (SDL_PollEvent(&event))")
        loop=host[start:host.index("            if(quit)break;",start)]
        start=host.index("                const int virtual_keys[]=")
        virtual=host[start:host.index("                if(requested||keys||window_command)",start)]
        constants=sorted(set(re.findall(r"\bSDL(?:K)?_[A-Z_0-9]+\b",loop+stub)))
        definitions="\n".join(f"constexpr int {name}={1000+i};" for i,name in enumerate(constants))
        source=target_dir/(side+".cpp");binary=target_dir/(side+".exe")
        source.write_text(stub.replace("// CONSTANTS",definitions).replace("// LOOP",loop).replace("// TOUCH KEYS",virtual),encoding="utf8")
        command=[str(compiler),"/nologo","/std:c++20","/EHsc","/utf-8","/I"+str(ROOT/"player/android"),str(source),"/Fe:"+str(binary),"/Fo:"+str(target_dir/(side+".obj"))]
        try:
            compile=subprocess.run(command,cwd=target_dir,env=env,capture_output=True,timeout=60)
            (target_dir/(side+"_compile.txt")).write_bytes(compile.stdout+compile.stderr)
            assert compile.returncode==0,compile.stdout.decode("utf8",errors="replace")
            execute=subprocess.run([str(binary)],cwd=target_dir,capture_output=True,timeout=20)
            assert execute.returncode==0,(execute.stdout+execute.stderr).decode("utf8",errors="replace")
            result[side]=json.loads(execute.stdout)
        finally:
            for suffix in (".exe",".obj",".pdb",".ilk"):
                artifact=target_dir/(side+suffix)
                if artifact.exists():artifact.unlink()
    after=result["after"]
    assert after["native_finger_clicks"]==after["native_pen_clicks"]==after["physical_mouse_clicks"]==500
    assert all(after[name]==0 for name in ("blackbar_clicks","synthetic_mouse_clicks","secondary_finger_clicks","owner_motion_errors","focus_or_pen_up_stuck_contacts"))
    result.update(status="passed",evidence=str(target_dir.relative_to(ROOT)))
    write_json(ROOT/"reports/tablet_direct_input_comparison.json",result)
    write_json(target_dir/"20261203_result.json",result)
    print(json.dumps(result))

if __name__=="__main__":main()
