"""Verify bounded Android cache policies and compare deterministic glyph-cache traces."""
from pathlib import Path
import json
import re
import statistics
import subprocess
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"convert"))
from port_common import ROOT,archive_dir,read_json,sha256,timestamp,write_json


JAVA=r'''
package org.majiro.player;
import java.nio.*;
import java.util.*;
public final class RenderMemoryChecks {
 static void check(boolean value,String why){if(!value)throw new AssertionError(why);}
 static int[] raster(int key){
  int[] mask=new int[96*24+2];mask[0]=96;mask[1]=24;
  for(int i=2;i<mask.length;i++)mask[i]=(key*17+i*31+(i>>>4))&255;
  return mask;
 }
 static String trace(boolean after){
  long total=8_000_000_000L;int heap=512;
  GlyphCache cache=after?new GlyphCache(RenderMemoryPolicy.glyphEntries(total,heap,false),
    RenderMemoryPolicy.glyphBytes(total,heap,false)):new GlyphCache(BASELINE_ENTRIES,BASELINE_BYTES);
  Object face=new Object();String[] keys=new String[192];
  for(int i=0;i<keys.length;i++)keys[i]="retained-line-"+i;
  long began=System.nanoTime(),hits=0,misses=0,allocated=0,checksum=0;
  for(int repeat=0;repeat<12;repeat++)for(int i=0;i<keys.length;i++){
   int[] value=cache.get(face,keys[i]);
   if(value==null){value=raster(i);cache.put(face,keys[i],value);misses++;allocated+=4L*value.length;}
   else hits++;
   for(int sample=2;sample<value.length;sample+=97)checksum=checksum*31+value[sample];
  }
  long elapsed=System.nanoTime()-began;
  return "{\"hits\":"+hits+",\"misses\":"+misses+",\"allocated_mask_bytes\":"+allocated+
    ",\"retained_bytes\":"+cache.bytes()+",\"retained_entries\":"+cache.size()+
    ",\"checksum\":\""+Long.toUnsignedString(checksum)+"\",\"elapsed_ns\":"+elapsed+"}";
 }
 static void policyChecks()throws Exception{
  long m=RenderMemoryPolicy.MIB;
  check(RenderMemoryPolicy.imageBytes(3_000_000_000L,2_000*m,128,false,1920,1080)==64*m,"low RAM cap");
  check(RenderMemoryPolicy.imageBytes(6_000_000_000L,3_000*m,256,false,1280,720)==192*m,"720p six GB budget");
  check(RenderMemoryPolicy.imageBytes(8_000_000_000L,4_000*m,512,false,1920,1080)==256*m,"1080p eight GB budget");
  check(RenderMemoryPolicy.imageBytes(8_000_000_000L,4_000*m,512,false,800,600)==64*m,"small games retain baseline");
  check(RenderMemoryPolicy.imageBytes(8_000_000_000L,4_000*m,512,true,1920,1080)==64*m,"low memory callback cap");
  check(RenderMemoryPolicy.imageBytes(8_000_000_000L,1_024*m,512,false,1920,1080)==128*m,"available-memory cap");
  check(RenderMemoryPolicy.imageBytes(8_000_000_000L,256*m,512,false,1920,1080)==64*m,"pressure fallback");
  check(RenderMemoryPolicy.imageBytes(0,0,0,true,-1,Integer.MAX_VALUE)==64*m,"unknown memory fallback");
  check(RenderMemoryPolicy.glyphEntries(6_000_000_000L,256,false)==256,"mid glyph entries");
  check(RenderMemoryPolicy.glyphBytes(6_000_000_000L,256,false)==24*m,"mid glyph bytes");
  check(RenderMemoryPolicy.glyphEntries(8_000_000_000L,512,false)==512,"high glyph entries");
  check(RenderMemoryPolicy.glyphBytes(8_000_000_000L,512,false)==32*m,"high glyph bytes");
  check(RenderMemoryPolicy.glyphEntries(8_000_000_000L,128,false)==32,"small heap glyph entries");
  check(RenderMemoryPolicy.glyphBytes(8_000_000_000L,512,true)==8*m,"low memory glyph bytes");
  GlyphCache bounded=new GlyphCache(2,64);
  Object face=new Object();int[] first={1,2,3};
  bounded.put(face,"one",first);bounded.put(face,"two",new int[]{4,5,6});
  check(bounded.get(face,"one")==first,"published mask identity");
  bounded.put(face,"three",new int[]{7,8,9});
  check(bounded.get(face,"two")==null&&bounded.get(face,"one")==first,"entry LRU");
  check(bounded.get(new Object(),"one")==null,"font identity");
  bounded.put(face,"huge",new int[100]);
  check(bounded.get(face,"one")==first&&bounded.bytes()<=64,"oversized mask preserves useful cache");
  ByteBuffer one=GlyphScratch.acquire(1024),two=GlyphScratch.acquire(512);
  check(one==two&&two.position()==0&&two.limit()==512,"scratch reuse resets bounds");
  ByteBuffer grown=GlyphScratch.acquire(2048);
  check(grown.capacity()>=2048&&grown!=one,"scratch growth");
  check(GlyphScratch.acquire(3*1024*1024)!=GlyphScratch.acquire(3*1024*1024),"large scratch not retained");
  check(GlyphScratch.acquire(1024)==grown,"large requests preserve bounded buffer");
  final ByteBuffer[] other=new ByteBuffer[1];
  Thread thread=new Thread(()->other[0]=GlyphScratch.acquire(1024));thread.start();thread.join();
  check(other[0]!=grown,"scratch thread isolation");
  try{GlyphScratch.acquire(-1);throw new AssertionError("negative scratch accepted");}
  catch(IllegalArgumentException expected){}
 }
 public static void main(String[] args)throws Exception{
  policyChecks();
  for(int warm=0;warm<5;warm++){trace(false);trace(true);}
  StringBuilder before=new StringBuilder("["),after=new StringBuilder("[");
  for(int round=0;round<7;round++){
   String old,newer;
   if((round&1)==0){old=trace(false);newer=trace(true);}else{newer=trace(true);old=trace(false);}
   if(round>0){before.append(',');after.append(',');}
   before.append(old);after.append(newer);
  }
  System.out.println("{\"status\":\"passed\",\"checks\":24,\"before\":"+before+
    "],\"after\":"+after+"]}");
 }
}
'''


def run():
    source_dir=ROOT/"player/android/src/org/majiro/player"
    before=ROOT/"archive/2026-12/20261203_performance_p0/before/player/android/src/org/majiro/player/GameBridge.java"
    # The cache algorithm is unchanged: only the constructor budget changes.
    # Pin its old limits so this guard also runs in a clean source checkout.
    baseline_entries,baseline_mib=32,8
    if before.is_file():
        match=re.search(r"glyphCache=new GlyphCache\((\d+),(\d+)L\*1024\*1024\)",before.read_text("utf8"))
        assert match and (int(match[1]),int(match[2]))==(baseline_entries,baseline_mib)
    folder=archive_dir("render_memory_policy")
    java_source=folder/"RenderMemoryChecks.java"
    java_source.write_text(JAVA.replace("BASELINE_ENTRIES",str(baseline_entries))
        .replace("BASELINE_BYTES",str(baseline_mib*1024*1024)+"L"),encoding="utf8")
    java=Path(read_json(ROOT/"reports/android_toolchain.json")["java"])/"bin"
    for label,command in (
        ("compile",[str(java/"javac.exe"),"-encoding","UTF-8","-d",str(folder),str(java_source),
                    *[str(source_dir/name)for name in("GlyphCache.java","GlyphScratch.java","RenderMemoryPolicy.java")]]),
        ("run",[str(java/"java.exe"),"-Xms64m","-Xmx128m","-cp",str(folder),"org.majiro.player.RenderMemoryChecks"]),
    ):
        result=subprocess.run(command,cwd=folder,capture_output=True,timeout=60)
        (folder/(label+".txt")).write_bytes(result.stdout+result.stderr)
        assert result.returncode==0,result.stderr.decode("utf8","replace")
    report=json.loads(result.stdout)
    baseline=report["before"][0];after=report["after"][0]
    assert all(row["checksum"]==baseline["checksum"]for group in("before","after")for row in report[group])
    report["comparison"]={
        "requests":2304,"distinct_layouts":192,
        "before_hits":baseline["hits"],"after_hits":after["hits"],
        "before_misses":baseline["misses"],"after_misses":after["misses"],
        "before_allocated_mask_bytes":baseline["allocated_mask_bytes"],
        "after_allocated_mask_bytes":after["allocated_mask_bytes"],
        "before_median_ms":statistics.median(row["elapsed_ns"]for row in report["before"])/1e6,
        "after_median_ms":statistics.median(row["elapsed_ns"]for row in report["after"])/1e6,
        "checksum":baseline["checksum"],
    }
    monitor=ROOT.parents[1]/"unified-launcher/engine-majiro/src/main/java/org/majiro/player/GamePerformanceMonitor.java"
    if monitor.is_file():
        monitor_text=monitor.read_text("utf8")
        assert 'output.write("RENDER_COUNTERS\\n"'in monitor_text
        assert 'output.write("RENDER_STATS\\n"'not in monitor_text
    native=(ROOT/"player/android/game_host.cpp").read_text("utf8")
    assert 'command=="RENDER_COUNTERS"'in native and 'response=render_stats(false)'in native
    report.update(timestamp=timestamp(),device_accessed=False,
        scope="production GlyphCache and RenderMemoryPolicy with a deterministic 192-mask repeat trace; not Android glyph raster or FPS",
        baseline_sha256=sha256(before)if before.is_file()else None,
        baseline_limits={"entries":baseline_entries,"bytes":baseline_mib*1024*1024},
        source_sha256={name:sha256(source_dir/name)for name in("GlyphCache.java","GlyphScratch.java","RenderMemoryPolicy.java")},
        hud_command="RENDER_COUNTERS",hud_source_verified=monitor.is_file(),
        evidence=str(folder.relative_to(ROOT)))
    write_json(folder/"report.json",report)
    write_json(ROOT/"reports/render_memory_policy.json",report)
    for generated in folder.rglob("*.class"):
        generated.unlink()
    print(json.dumps(report["comparison"]))
    return report


if __name__=="__main__":run()
