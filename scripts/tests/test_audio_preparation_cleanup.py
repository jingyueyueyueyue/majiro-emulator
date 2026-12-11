"""Run production async audio ownership against decoder failures and stale callbacks."""
from pathlib import Path
import json
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"convert"))
from port_common import ROOT,archive_dir,read_json,sha256,timestamp,write_json


def method(source,signature):
    start=source.index(signature);at=source.index("{",start);depth=1;cursor=at+1
    while depth:
        if source[cursor]=='{':depth+=1
        elif source[cursor]=='}':depth-=1
        cursor+=1
    return source[start:cursor]


MOCK=r"""
package org.majiro.player;
import java.util.*;
import java.util.concurrent.*;
public final class GameBridge {
 static String mediaError;
 static final Object context=new Object();
 static void setMediaError(String value){mediaError=value;}
 static void wakeGame(){}
 static final HashMap<String,MediaPlayer> players=new HashMap<>(),nextPlayers=new HashMap<>();
 static final HashMap<String,Boolean> audioCompletion=new HashMap<>();
 static final HashMap<String,String> audioSourcePaths=new HashMap<>();
 static final HashMap<String,Integer> levels=new HashMap<>();
 static final HashMap<String,Object> audioFades=new HashMap<>();
 static final HashMap<String,AudioRequest> audioRequests=new HashMap<>();
 static final ScheduledExecutorService audioFadeExecutor=Executors.newSingleThreadScheduledExecutor(runnable->{
  Thread thread=new Thread(runnable,"majiro-audio-fades");thread.setDaemon(true);return thread;
 });
 static final AudioLifecycle<MediaPlayer> audioLifecycle=new AudioLifecycle<>(players,new AudioLifecycle.Transport<MediaPlayer>(){
  public boolean playing(MediaPlayer p){return p.isPlaying();}
  public boolean pause(MediaPlayer p){if(!p.isPlaying())return false;p.playing=false;return true;}
  public void start(MediaPlayer p){p.start();}
 });
 static final class PlaybackParams {
  PlaybackParams setSpeed(float value){return this;}PlaybackParams setPitch(float value){return this;}
 }
 static final class MediaSourceRegistry {
  static int created,closed,opened;
  static void reset(){created=closed=opened=0;}
  static Lease acquire(String path){++created;++opened;return new Lease(path);}
  static final class Lease {
   private final String file;private boolean closed;
   Lease(String file){this.file=file;}
   String path(){if(closed)throw new IllegalStateException("lease closed");return file;}
   void set(MediaPlayer player,Object context){if(closed)throw new IllegalStateException("lease closed");player.setDataSource(file);}
   void close(){if(closed)return;closed=true;++MediaSourceRegistry.closed;--MediaSourceRegistry.opened;}
  }
 }
 static final class MediaPlayer{
  static int created,released,failNth;static String phase="";
  final int id=++created;boolean dead,playing;float left,right;MediaPlayer nextMedia;
  int asyncCalls,starts,seeks;
  interface OnPreparedListener{void onPrepared(MediaPlayer p);}
  interface OnCompletionListener{void onCompletion(MediaPlayer p);}
  interface OnErrorListener{boolean onError(MediaPlayer p,int what,int extra);}
  interface OnSeekCompleteListener{void onSeekComplete(MediaPlayer p);}
  OnPreparedListener prepared;OnCompletionListener completion;OnErrorListener error;OnSeekCompleteListener seek;
  void check(String at){if(id==failNth&&phase.equals(at))throw new IllegalStateException(at);}
  void setDataSource(String p){check("source");}
  void setLooping(boolean b){}
  void prepareAsync(){++asyncCalls;check("prepare");}
  void setNextMediaPlayer(MediaPlayer p){check("next");nextMedia=p;}
  void setVolume(float l,float r){check("volume");left=l;right=r;}
  void setPlaybackParams(PlaybackParams params){}
  void setOnPreparedListener(OnPreparedListener l){prepared=l;}
  void setOnCompletionListener(OnCompletionListener l){completion=l;}
  void setOnErrorListener(OnErrorListener l){error=l;}
  void setOnSeekCompleteListener(OnSeekCompleteListener l){seek=l;}
  void start(){check("start");++starts;playing=true;}
  void pause(){playing=false;}
  boolean isPlaying(){return playing;}
  void seekTo(int offset){++seeks;check("seek");}
  void release(){if(dead)throw new AssertionError("double release");dead=true;playing=false;++released;}
  void firePrepared(){if(prepared!=null)prepared.onPrepared(this);}
  void fireSeek(){if(seek!=null)seek.onSeekComplete(this);}
  void fireCompletion(){if(completion!=null)completion.onCompletion(this);}
 }
 // METHODS
 static void resetFixture(){
  players.clear();nextPlayers.clear();audioRequests.clear();audioCompletion.clear();audioSourcePaths.clear();
  levels.clear();audioFades.clear();audioLifecycle.reset();MediaSourceRegistry.reset();
  MediaPlayer.created=MediaPlayer.released=0;MediaPlayer.failNth=0;MediaPlayer.phase="";mediaError=null;
 }
 static void assertReleased(String boundary){
  if(!players.isEmpty()||!nextPlayers.isEmpty()||!audioRequests.isEmpty())
   throw new AssertionError("decoder ownership remains after "+boundary);
  if(MediaPlayer.created!=MediaPlayer.released)
   throw new AssertionError("decoder leak after "+boundary+": "+MediaPlayer.created+"/"+MediaPlayer.released);
  if(MediaSourceRegistry.opened!=0||MediaSourceRegistry.created!=MediaSourceRegistry.closed)
   throw new AssertionError("source lease leak after "+boundary);
  if(audioLifecycle.active("music"))throw new AssertionError("channel revived after "+boundary);
 }
 static void assertClean(String boundary){
  assertReleased(boundary);
  if(!audioSourcePaths.isEmpty()||!levels.isEmpty()||!audioFades.isEmpty())
   throw new AssertionError("channel metadata remains after "+boundary);
 }
 public static void main(String[]args)throws Exception{
  int checks=0;
  for(int nth:new int[]{1,2})for(String phase:new String[]{"source","prepare","volume","next","start","seek"}){
   if(nth==2&&(phase.equals("next")||phase.equals("start")||phase.equals("seek")))continue;
   resetFixture();MediaPlayer.failNth=nth;MediaPlayer.phase=phase;
   boolean synchronous=phase.equals("source")||phase.equals("prepare"),thrown=false;
   try{
    audio("play","music","first.ogg","second.ogg",true,700,0,0,phase.equals("seek")?25:0,false);
    if(synchronous)throw new AssertionError("synchronous failure missing "+nth+" "+phase);
    MediaPlayer first=players.get("music"),second=nextPlayers.get("music");
    if(first==null||second==null)throw new AssertionError("pending owners missing "+nth+" "+phase);
    first.firePrepared();second.firePrepared();
   }catch(IllegalStateException expected){thrown=true;}
   if(synchronous&&!thrown)throw new AssertionError("expected setup failure "+nth+" "+phase);
   if(!synchronous){
    if(thrown)throw new AssertionError("async callback escaped failure "+nth+" "+phase);
    if(mediaError==null)throw new AssertionError("async failure was not reported "+nth+" "+phase);
   }
   assertReleased(nth+" "+phase);
   audio("stop","music","","",false,0,0,0,0,false);
   assertClean(nth+" "+phase+" terminal stop");++checks;
  }

  resetFixture();
  audio("play","music","first.ogg","second.ogg",true,700,0,0,0,false);
  MediaPlayer first=players.get("music"),second=nextPlayers.get("music");
  if(first.asyncCalls!=1||second.asyncCalls!=1||first.starts!=0||!audioLifecycle.active("music"))
   throw new AssertionError("pending prepareAsync lifecycle");
  first.firePrepared();
  if(first.starts!=0)throw new AssertionError("intro started before loop preparation");
  second.firePrepared();
  if(first.starts!=1||first.nextMedia==null)throw new AssertionError("prepared intro did not link/start");
  first.playing=false;second.playing=true;first.fireCompletion();
  if(players.get("music")!=second||MediaPlayer.released!=1||MediaSourceRegistry.opened!=1)
   throw new AssertionError("intro promotion ownership");
  audio("stop","music","","",false,0,0,0,0,false);
  assertClean("prepared promotion stop");

  resetFixture();
  audio("play","music","first.ogg","second.ogg",true,700,0,0,0,false);
  first=players.get("music");second=nextPlayers.get("music");
  audio("stop","music","","",false,0,0,0,0,false);
  assertClean("pending stop");
  first.firePrepared();second.firePrepared();first.fireSeek();
  assertClean("stale callbacks after pending stop");

  resetFixture();
  audio("play","music","first.ogg","second.ogg",true,700,0,0,25,false);
  first=players.get("music");second=nextPlayers.get("music");
  first.firePrepared();second.firePrepared();
  if(first.seeks!=1||first.starts!=0)throw new AssertionError("restore seek did not gate pending start");
  first.fireSeek();
  if(first.starts!=1)throw new AssertionError("seek completion did not start playback");
  audio("stop","music","","",false,0,0,0,0,false);
  assertClean("seek completion stop");

  resetFixture();
  audio("play","music","first.ogg","",false,700,0,0,0,true);
  first=players.get("music");first.firePrepared();
  if(first.starts!=0||!audioLifecycle.active("music"))throw new AssertionError("initially paused prepared state");
  audio("resume","music","","",false,0,0,0,0,false);
  if(first.starts!=1)throw new AssertionError("paused prepared channel did not resume");
  audio("stop","music","","",false,0,0,0,0,false);
  assertClean("paused prepared stop");

  audioFadeExecutor.shutdownNow();
  System.out.println("{\"status\":\"passed\",\"failure_boundaries\":"+checks+
   ",\"normal_cleanup\":true,\"async_lifecycle_scenarios\":4,\"lease_cleanup\":true,\"stale_callbacks_ignored\":true}");
 }
}
"""


def main():
    source=ROOT/"player/android/src/org/majiro/player/GameBridge.java";text=source.read_text(encoding="utf8")
    parts=[method(text,signature)for signature in(
        "private static final class AudioRequest", "private static void retireAudio(",
        "private static void failAudio(", "private static void finishAudioPreparation(",
        "private static void audioPrepared(", "public static synchronized boolean audio(",
        "private static void applyVolume(", "private static void startAudioFade(",
        "private static void observeAudio(", "private static void promoteAudio(",
        "private static MediaPlayer currentAudio(", "private static void applyPlaybackParams(")]
    audio=method(text,"public static synchronized boolean audio(")
    assert ".prepare(" not in audio and audio.count(".prepareAsync()") == 2
    production="\n".join(parts).replace("android.media.PlaybackParams","PlaybackParams")
    folder=archive_dir("audio_preparation_cleanup");src=folder/"GameBridge.java"
    src.write_text(MOCK.replace("// METHODS",production),encoding="utf8")
    clock=folder/"SystemClock.java";clock.write_text("package android.os;public final class SystemClock{public static long uptimeMillis(){return System.nanoTime()/1000000;}}",encoding="utf8")
    java=Path(read_json(ROOT/"reports/android_toolchain.json")["java"])/"bin"
    compile=subprocess.run([str(java/"javac.exe"),"-encoding","UTF-8","-d",str(folder),
        str(src),str(clock),str(ROOT/"player/android/src/org/majiro/player/AudioLifecycle.java")],
        capture_output=True,timeout=30)
    (folder/"compile.txt").write_bytes(compile.stdout+compile.stderr)
    if compile.returncode:raise RuntimeError("audio fixture compile: "+str(folder/"compile.txt"))
    result=subprocess.run([str(java/"java.exe"),"-cp",str(folder),"org.majiro.player.GameBridge"],
        capture_output=True,timeout=10)
    (folder/"run.txt").write_bytes(result.stdout+result.stderr)
    if result.returncode:raise RuntimeError("audio preparation cleanup failed: "+str(folder/"run.txt"))
    report=json.loads(result.stdout.decode("utf8"));report.update(timestamp=timestamp(),source_sha256=sha256(source),
        evidence=str(folder.relative_to(ROOT)),device_accessed=False,
        scope="production AudioRequest/audio ownership slices with controlled prepareAsync callbacks; decoder and MediaSourceRegistry lease cleanup on setup/callback failures, pending stop, promotion, seek and stale callbacks")
    write_json(ROOT/"reports/audio_preparation_cleanup.json",report)
    print(json.dumps(report,ensure_ascii=False))
    return 0


if __name__=="__main__":raise SystemExit(main())
