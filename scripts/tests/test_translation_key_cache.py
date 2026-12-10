"""Compare production translation key generation with its pinned pre-optimization source."""
from pathlib import Path
import hashlib
import json
import os
import statistics
import subprocess
import sys

sys.path[:0]=[str(Path(__file__).resolve().parents[1]/"convert")]
from port_common import ROOT,archive_dir,read_json,sha256,timestamp,write_json
from test_translation_service import SOURCES

BASELINE_SHA256="ac4a2249a0993ba63ca80dbb3b1129302b0e1fb1c73e5ae33de7ada4706e99b0"
HARNESS=r'''
package org.majiro.player;
import java.lang.management.ManagementFactory;
import java.lang.reflect.*;
import java.security.*;
import java.util.*;
import java.util.concurrent.atomic.AtomicLong;
import com.sun.management.ThreadMXBean;
public final class TranslationKeyChecks {
 static int checks;
 static final AtomicLong digests=new AtomicLong();
 static volatile long sink;
 static final ThreadMXBean allocations=(ThreadMXBean)ManagementFactory.getThreadMXBean();
 public static final class CountingSha extends MessageDigestSpi {
  final MessageDigest delegate;
  public CountingSha(){try{delegate=MessageDigest.getInstance("SHA-256","SUN");}catch(Exception e){throw new IllegalStateException(e);}}
  protected void engineUpdate(byte input){delegate.update(input);}
  protected void engineUpdate(byte[] input,int start,int count){delegate.update(input,start,count);}
  protected byte[] engineDigest(){digests.incrementAndGet();return delegate.digest();}
  protected void engineReset(){delegate.reset();}
 }
 static void check(boolean value,String name){++checks;if(!value)throw new AssertionError(name);}
 static String key(Method method,TranslationSettings settings,String game,String id)throws Exception {
  return (String)method.invoke(null,settings,game,id);
 }
 static long bytes(){return allocations.getThreadAllocatedBytes(Thread.currentThread().getId());}
 static String trace(Method method,TranslationSettings settings)throws Exception {
  // Reset only the memo namespace before measurement so each paired run is cold.
  java.lang.reflect.Field field=TranslationService.class.getDeclaredField("cacheKeys");field.setAccessible(true);
  ((TranslationCacheKeys)field.get(null)).get("reset","reset","reset","reset");
  String[] ids=new String[128];for(int i=0;i<ids.length;++i)ids[i]="source-sha256:line-"+i;
  digests.set(0);long allocated=bytes(),began=System.nanoTime(),checksum=0;
  for(int repeat=0;repeat<32;++repeat)for(String id:ids)checksum=checksum*31+key(method,settings,"benchmark-game",id).hashCode();
  long elapsed=System.nanoTime()-began;allocated=bytes()-allocated;sink=checksum;
  return "{\"requests\":4096,\"distinct_ids\":128,\"sha256_calls\":"+digests.get()+
   ",\"elapsed_ns\":"+elapsed+",\"allocated_bytes\":"+allocated+",\"checksum\":\""+checksum+"\"}";
 }
 static void compatibility(Method old,Method newer,TranslationSettings settings)throws Exception {
  String[][] cases={{"","","",""},{"url","model","game","line"},
   {"https://api.example/v1","model-2","game-a","same-line"},
   {"https://api.example/v1","model-2","game-b","same-line"},
   {"\u65e5\u672c\u8a9e","\u4e2d\u6587","\ud83d\udc31","\u3053\u3093\u306b\u3061\u306f"},
   {"a\nb","c","d","e"},{"a","b\nc","d","e"},
   {"url","model","game","unpaired-\ud800"}};
  for(String[] row:cases) {
   settings.url=row[0];settings.model=row[1];String expected=key(old,settings,row[2],row[3]);
   String actual=key(newer,settings,row[2],row[3]);
   check(expected.equals(actual)&&actual.matches("[0-9a-f]{64}"),"persisted key compatibility");
  }
  settings.url="url";settings.model="model";
  String original=key(newer,settings,"game","same-line");
  settings.model="different";check(!key(newer,settings,"game","same-line").equals(original),"model isolation");
  settings.model="model";settings.url="different";check(!key(newer,settings,"game","same-line").equals(original),"provider isolation");
  settings.url="url";check(!key(newer,settings,"other-game","same-line").equals(original),"game isolation");
  check(key(newer,settings,"game","same-line").equals(original),"namespace return keeps disk identity");
  TranslationCacheKeys bounded=new TranslationCacheKeys();
  for(int i=0;i<512;++i)bounded.get("u","m","g","line-"+i);
  digests.set(0);bounded.get("u","m","g","line-0");check(digests.get()==0,"warm hit avoids SHA-256");
  bounded.get("u","m","g","line-512");digests.set(0);
  bounded.get("u","m","g","line-0");check(digests.get()==0,"recent entry preserved");
  bounded.get("u","m","g","line-1");check(digests.get()==1,"least recently used evicted");
  Field keys=TranslationCacheKeys.class.getDeclaredField("keys");keys.setAccessible(true);
  Field chars=TranslationCacheKeys.class.getDeclaredField("idChars");chars.setAccessible(true);
  check(((Map<?,?>)keys.get(bounded)).size()==512,"entry count bounded");
  for(int i=0;i<300;++i)bounded.get("u","m","long-game",String.format("%01024d",i));
  check(chars.getInt(bounded)<=128*1024&&((Map<?,?>)keys.get(bounded)).size()==128,"retained ID characters bounded");
  bounded.get("u","m","g",new String(new char[128*1024+1]));
  check(chars.getInt(bounded)==0,"oversized ID not retained");
  // Concurrent lookups must publish one identity and compute one digest.
  TranslationCacheKeys concurrent=new TranslationCacheKeys();digests.set(0);Thread[] threads=new Thread[8];
  final Throwable[] failures=new Throwable[threads.length];
  String expected=key(old,settings,"concurrent","same");digests.set(0);
  for(int i=0;i<threads.length;++i){final int slot=i;threads[i]=new Thread(()->{
   try{for(int j=0;j<100;++j)if(!concurrent.get(settings.url,settings.model,"concurrent","same").equals(expected))throw new AssertionError("concurrent identity");}
   catch(Throwable error){failures[slot]=error;}});threads[i].start();}
  for(Thread thread:threads)thread.join();for(Throwable failure:failures)check(failure==null,"concurrent identity");
  check(digests.get()==1,"concurrent digest deduplicated");
 }
 public static void main(String[] args)throws Exception {
  Provider counter=new Provider("TranslationBenchCounter","1.0","fixture SHA call counting"){};
  counter.put("MessageDigest.SHA-256",CountingSha.class.getName());Security.insertProviderAt(counter,1);
  Method old=TranslationServiceBefore.class.getDeclaredMethod("cacheKey",TranslationSettings.class,String.class,String.class);
  Method newer=TranslationService.class.getDeclaredMethod("cacheKey",TranslationSettings.class,String.class,String.class);
  old.setAccessible(true);newer.setAccessible(true);TranslationSettings settings=new TranslationSettings();
  compatibility(old,newer,settings);settings.url="https://api.example/v1";settings.model="fixture-model";
  for(int warm=0;warm<2;++warm){trace(old,settings);trace(newer,settings);}
  StringBuilder before=new StringBuilder("["),after=new StringBuilder("[");
  for(int round=0;round<6;++round){String b,a;
   if((round&1)==0){b=trace(old,settings);a=trace(newer,settings);}else{a=trace(newer,settings);b=trace(old,settings);}
   if(round>0){before.append(',');after.append(',');}before.append(b);after.append(a);
  }
  System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"before\":"+before+"],\"after\":"+after+"]}");
 }
}
'''


def main():
    folder=archive_dir("translation_key_cache")
    source_dir=ROOT/"player/android/src/org/majiro/player"
    baseline_path=ROOT/"archive/2026-12/20261203_translation_key_cache/before/TranslationService.java"
    if baseline_path.is_file():
        baseline=baseline_path.read_bytes()
    else:
        baseline=subprocess.check_output(["git","show","a7ebf14:player/android/src/org/majiro/player/TranslationService.java"],cwd=ROOT)
    # CRLF is ignored only for pinning a clean Git checkout of the same source.
    assert hashlib.sha256(baseline).hexdigest()==BASELINE_SHA256 or hashlib.sha256(baseline.replace(b"\n",b"\r\n")).hexdigest()==BASELINE_SHA256
    before=folder/"TranslationServiceBefore.java"
    before.write_text(baseline.decode("utf8").replace("TranslationService","TranslationServiceBefore"),encoding="utf8")
    paths=[before,source_dir/"TranslationService.java",source_dir/"TranslationCacheKeys.java"]
    for name,content in SOURCES.items():
        if name.endswith("TranslationFixture.java"):continue
        path=folder/"src"/name;path.parent.mkdir(parents=True,exist_ok=True);path.write_text(content,encoding="utf8");paths.append(path)
    harness=folder/"TranslationKeyChecks.java";harness.write_text(HARNESS,encoding="utf8");paths.append(harness)
    classes=folder/"classes";classes.mkdir()
    java=Path(read_json(ROOT/"reports/android_toolchain.json")["java"])/"bin"
    jar=ROOT/"references/player/testing-json/json-20240303.jar"
    assert sha256(jar)=="3cf6cd6892e32e2b4c1c39e0f52f5248a2f5b37646fdfbb79a66b46b618414ed"
    try:
        for label,command in (
            ("compile",[str(java/"javac.exe"),"-encoding","UTF-8","-cp",str(jar),"-d",str(classes),*map(str,paths)]),
            ("run",[str(java/"java.exe"),"-Xms64m","-Xmx128m","-cp",os.pathsep.join(map(str,(classes,jar))),"org.majiro.player.TranslationKeyChecks"]),
        ):
            output=subprocess.run(command,cwd=folder,capture_output=True,timeout=60)
            (folder/(label+".txt")).write_bytes(output.stdout+output.stderr)
            assert output.returncode==0,output.stderr.decode("utf8","replace")
        report=json.loads(output.stdout)
        assert all(row["sha256_calls"]==4096 for row in report["before"])
        assert all(row["sha256_calls"]==128 for row in report["after"])
        assert len({row["checksum"]for key in("before","after")for row in report[key]})==1
        comparison={"requests":4096,"distinct_ids":128,"before_sha256_calls":4096,"after_sha256_calls":128}
        for label in("before","after"):
            comparison[label+"_median_ms"]=statistics.median(row["elapsed_ns"]for row in report[label])/1e6
            comparison[label+"_median_allocated_bytes"]=statistics.median(row["allocated_bytes"]for row in report[label])
        report.update(timestamp=timestamp(),comparison=comparison,device_accessed=False,external_api_called=False,
            scope="production private cacheKey calls, fixed 4096 lookups of 128 line IDs, paired JVM runs; not game FPS or device timing",
            baseline_sha256=hashlib.sha256(baseline).hexdigest(),
            source_sha256={name:sha256(source_dir/name)for name in("TranslationService.java","TranslationCacheKeys.java")},
            bounds={"entries":512,"retained_id_characters":128*1024,"namespaces":1},evidence=str(folder.relative_to(ROOT)))
        write_json(folder/"report.json",report);write_json(ROOT/"reports/translation_key_cache.json",report)
        print(json.dumps(comparison));return report
    finally:
        for generated in classes.rglob("*.class"):generated.unlink()


if __name__=="__main__":main()
