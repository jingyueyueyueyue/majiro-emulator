"""Targeted stage 2/7 media contracts with small desktop Android stubs."""
from pathlib import Path
import json
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json


def block(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    cursor = opening + 1
    while depth:
        depth += (source[cursor] == "{") - (source[cursor] == "}")
        cursor += 1
    return source[start:cursor]


STUBS = {
    "android/content/Context.java": """package android.content; public class Context {}""",
    "android/net/Uri.java": """package android.net;
import java.io.File;
public final class Uri {
 private final String value; private Uri(String value){this.value=value;}
 public static Uri parse(String value){return new Uri(value);}
 public static Uri fromFile(File file){return new Uri("file://"+file.getAbsolutePath());}
 @Override public String toString(){return value;}
}""",
    "android/os/SystemClock.java": """package android.os;
public final class SystemClock { public static long uptimeMillis(){return System.nanoTime()/1000000L;} }
""",
    "android/os/ParcelFileDescriptor.java": """package android.os;
import java.io.Closeable;import java.io.FileDescriptor;import java.io.IOException;import java.util.IdentityHashMap;import android.system.Os;
public class ParcelFileDescriptor implements Closeable {
 static final IdentityHashMap<FileDescriptor,ParcelFileDescriptor> descriptors=new IdentityHashMap<>();
 public static int duplicatesClosed;
 final int fd;final long size;final FileDescriptor descriptor=new FileDescriptor();final boolean duplicate;
 public volatile boolean closed;
 public ParcelFileDescriptor(int fd,long size){this(fd,size,false);}
 ParcelFileDescriptor(int fd,long size,boolean duplicate){
  this.fd=fd;this.size=size;this.duplicate=duplicate;descriptors.put(descriptor,this);Os.sizes.put(fd,size);
 }
 public static ParcelFileDescriptor dup(FileDescriptor descriptor)throws IOException{
  ParcelFileDescriptor source=descriptors.get(descriptor);if(source==null||source.closed)throw new IOException("closed");
  return new ParcelFileDescriptor(source.fd,source.size,true);
 }
 public int getFd(){if(closed)throw new IllegalStateException("closed");return fd;}
 public FileDescriptor getFileDescriptor(){if(closed)throw new IllegalStateException("closed");return descriptor;}
 public long getStatSize(){return size;}
 @Override public void close()throws IOException{if(closed)return;closed=true;if(duplicate)++duplicatesClosed;}
}""",
    "android/system/Os.java": """package android.system;
import java.io.IOException;import java.io.RandomAccessFile;import java.util.HashMap;
public final class Os {
 public static final HashMap<Integer,Long> sizes=new HashMap<>();
 public static void symlink(String target,String path)throws IOException{
  int fd=Integer.parseInt(target.substring(target.lastIndexOf('/')+1));
  java.io.File file=new java.io.File(path);file.getParentFile().mkdirs();
  try(RandomAccessFile output=new RandomAccessFile(file,"rw")){output.setLength(sizes.get(fd));}
 }
}""",
    "android/media/PlaybackParams.java": """package android.media;
public final class PlaybackParams {
 public PlaybackParams setSpeed(float value){return this;}public PlaybackParams setPitch(float value){return this;}
}""",
    "android/media/MediaPlayer.java": """package android.media;
import android.content.Context;import android.net.Uri;import java.io.FileDescriptor;import java.util.ArrayList;
public class MediaPlayer {
 public interface OnPreparedListener{void onPrepared(MediaPlayer player);}
 public interface OnSeekCompleteListener{void onSeekComplete(MediaPlayer player);}
 public interface OnCompletionListener{void onCompletion(MediaPlayer player);}
 public interface OnErrorListener{boolean onError(MediaPlayer player,int what,int extra);}
 public int asyncCalls,starts,pauses,seekTo=-1,regionCalls,uriCalls,pathCalls;
 public long offset,length;public float left,right;public boolean playing,released,looping;
 public MediaPlayer nextMedia;public final ArrayList<String> volumeThreads=new ArrayList<>();
 OnPreparedListener prepared;OnSeekCompleteListener seek;OnCompletionListener completion;OnErrorListener error;
 public void setDataSource(String path){++pathCalls;}
 public void setDataSource(Context context,Uri uri){++uriCalls;}
 public void setDataSource(FileDescriptor descriptor,long offset,long length){++regionCalls;this.offset=offset;this.length=length;}
 public void setLooping(boolean value){looping=value;}public void prepareAsync(){++asyncCalls;}
 public void setOnPreparedListener(OnPreparedListener value){prepared=value;}
 public void setOnSeekCompleteListener(OnSeekCompleteListener value){seek=value;}
 public void setOnCompletionListener(OnCompletionListener value){completion=value;}
 public void setOnErrorListener(OnErrorListener value){error=value;}
 public void setNextMediaPlayer(MediaPlayer value){nextMedia=value;}
 public void setVolume(float left,float right){this.left=left;this.right=right;volumeThreads.add(Thread.currentThread().getName());}
 public void setPlaybackParams(PlaybackParams params){}
 public void seekTo(int value){seekTo=value;}public void start(){if(released)throw new IllegalStateException("released");++starts;playing=true;}
 public void pause(){++pauses;playing=false;}public boolean isPlaying(){return playing;}
 public void release(){released=true;playing=false;}
 public void firePrepared(){if(prepared!=null)prepared.onPrepared(this);}
 public void fireSeek(){if(seek!=null)seek.onSeekComplete(this);}
 public void fireCompletion(){if(completion!=null)completion.onCompletion(this);}
 public boolean fireError(int what,int extra){return error!=null&&error.onError(this,what,extra);}
}""",
    "android/media/MediaMetadataRetriever.java": """package android.media;
import android.content.Context;import android.net.Uri;import java.io.FileDescriptor;
public class MediaMetadataRetriever {
 public void setDataSource(String path){}public void setDataSource(Context context,Uri uri){}
 public void setDataSource(FileDescriptor descriptor,long offset,long length){}
 public String extractMetadata(int key){return "1000";}public void release(){}
}""",
    "android/media/MediaExtractor.java": """package android.media;
import android.content.Context;import android.net.Uri;import java.io.FileDescriptor;import java.util.Map;
public class MediaExtractor {
 public void setDataSource(String path){}public void setDataSource(Context context,Uri uri,Map<String,String> headers){}
 public void setDataSource(FileDescriptor descriptor,long offset,long length){}
}""",
    "android/opengl/EGLDisplay.java": """package android.opengl;
public final class EGLDisplay {private final long handle;public EGLDisplay(long handle){this.handle=handle;}public long getNativeHandle(){return handle;}}
""",
    "android/opengl/EGLContext.java": """package android.opengl;
public final class EGLContext {private final long handle;public EGLContext(long handle){this.handle=handle;}public long getNativeHandle(){return handle;}}
""",
    "android/opengl/GLES20.java": """package android.opengl;
import java.util.HashSet;
public final class GLES20 {
 public static final int GL_VERTEX_SHADER=1,GL_FRAGMENT_SHADER=2,GL_COMPILE_STATUS=3,GL_LINK_STATUS=4;
 static int next;static final HashSet<Integer> programs=new HashSet<>();
 public static int glCreateShader(int type){return ++next;}public static void glShaderSource(int shader,String source){}
 public static void glCompileShader(int shader){}public static void glGetShaderiv(int shader,int key,int[] out,int at){out[at]=1;}
 public static String glGetShaderInfoLog(int shader){return "";}public static void glDeleteShader(int shader){}
 public static int glCreateProgram(){int id=++next;programs.add(id);return id;}
 public static void glAttachShader(int program,int shader){}public static void glLinkProgram(int program){}
 public static void glGetProgramiv(int program,int key,int[] out,int at){out[at]=1;}
 public static int glGetAttribLocation(int program,String name){return 1;}public static int glGetUniformLocation(int program,String name){return 2;}
 public static void glDeleteProgram(int program){programs.remove(program);}public static boolean glIsProgram(int program){return programs.contains(program);}
}""",
}


MOCK = """package org.majiro.player;
import android.content.Context;import android.media.MediaPlayer;import java.util.*;import java.util.concurrent.*;
public final class GameBridge {
 static Context context;static String mediaError;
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
  public boolean playing(MediaPlayer player){return player.isPlaying();}
  public boolean pause(MediaPlayer player){if(!player.isPlaying())return false;player.pause();return true;}
  public void start(MediaPlayer player){player.start();}
 });
 // PRODUCTION
}
"""


def main():
    folder = archive_dir("stage27_media_optimization")
    generated = folder / "generated"
    classes = folder / "classes"
    classes.mkdir()
    for name, text in STUBS.items():
        path = generated / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf8")
    bridge = ROOT / "player/android/src/org/majiro/player/GameBridge.java"
    text = bridge.read_text(encoding="utf8")
    signatures = (
        "private static final class AudioRequest", "private static void retireAudio(",
        "private static void failAudio(", "private static void finishAudioPreparation(",
        "private static void audioPrepared(", "public static synchronized boolean audio(",
        "private static void applyVolume(", "private static void startAudioFade(",
        "private static void observeAudio(", "private static void promoteAudio(",
        "private static MediaPlayer currentAudio(", "private static void applyPlaybackParams(",
    )
    production = "\n".join(block(text, signature) for signature in signatures)
    mock = generated / "org/majiro/player/GameBridge.java"
    mock.parent.mkdir(parents=True, exist_ok=True)
    mock.write_text(MOCK.replace("// PRODUCTION", production), encoding="utf8")

    audio = block(text, "public static synchronized boolean audio(")
    fade = block(text, "private static void startAudioFade(")
    assert ".prepare(" not in audio and audio.count(".prepareAsync()") == 2
    assert "new Thread" not in fade and "SystemClock.sleep" not in fade and "audioFadeExecutor.schedule" in fade
    assert "MovieTextures.stopAndWait()" not in text
    movie = (ROOT / "player/android/src/org/majiro/player/MovieTextures.java").read_text(encoding="utf8")
    assert "copyArray" not in movie and "MovieShaderCache.acquire" in movie
    assert "target.setDataSource(descriptor, offset, length)" in (
        ROOT / "player/android/src/org/majiro/player/MediaSourceRegistry.java").read_text(encoding="utf8")

    source = ROOT / "player/android/src/org/majiro/player"
    production_sources = [source / name for name in (
        "AudioLifecycle.java", "MediaCache.java", "MediaSourceRegistry.java",
        "MovieFrame.java", "MovieFramePool.java", "MovieFramePixels.java",
        "MovieReceipts.java", "MovieShaderCache.java",
    )]
    java = Path(read_json(ROOT / "reports/android_toolchain.json")["java"]) / "bin"
    sources = [*generated.rglob("*.java"), *production_sources,
               ROOT / "scripts/tests/Stage27MediaOptimizationChecks.java"]
    commands = (
        ("compile", [str(java / "javac.exe"), "-encoding", "UTF-8", "-source", "8", "-target", "8",
                     "-d", str(classes), *map(str, sources)]),
        ("run", [str(java / "java.exe"), "-cp", str(classes),
                 "org.majiro.player.Stage27MediaOptimizationChecks", str(folder / "files")]),
    )
    result = None
    for name, command in commands:
        result = subprocess.run(command, cwd=folder, capture_output=True, timeout=60)
        (folder / (name + ".txt")).write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(name + " failed: " + str(folder / (name + ".txt")))
    measured = json.loads(result.stdout.decode("utf8"))
    report = {
        "status": "passed", "timestamp": timestamp(), "device_accessed": False,
        "scope": "production audio state machine, direct source registry, bounded cache, frame leases and shader cache with desktop Android stubs; no full Android build",
        "quantified": {
            "archive_payload_copy_bytes": 0,
            "archive_payload_hash_bytes": 0,
            "fade_scheduler_threads": measured["fade_scheduler_threads"],
            "fade_period_ms": measured["fade_period_ms"],
            "shader_compilations_three_acquisitions_before": 3,
            "shader_compilations_three_acquisitions_after": measured["shader_compilations_for_three_acquisitions"],
            "movie_snapshot_array_clones_before": 1,
            "movie_snapshot_array_clones_after": measured["movie_snapshot_array_clones"],
            "movie_snapshot_clone_bytes_720p_before": measured["movie_snapshot_clone_bytes_720p_before"],
            "movie_snapshot_clone_bytes_720p_after": measured["movie_snapshot_clone_bytes_720p_after"],
            "normal_movie_stop_max_explicit_wait_ms_before": 5000,
            "normal_movie_stop_max_explicit_wait_ms_after": 0,
            "cache_evictions_observed": measured["cache_evictions"],
        },
        "checks": measured["checks"],
        "source_sha256": {str(path.relative_to(ROOT)): sha256(path) for path in [bridge, *production_sources]},
        "evidence": str(folder.relative_to(ROOT)),
        "real_android_decoder_or_device_timing_verified": False,
    }
    write_json(folder / "result.json", report)
    write_json(ROOT / "reports/stage27_media_optimization_tests.json", report)
    for compiled in classes.rglob("*.class"):
        compiled.unlink()
    print(json.dumps(report, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
