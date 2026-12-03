"""Check production EXE stream parsing and measure JVM startup allocations."""
from pathlib import Path
import argparse
import hashlib
import json
import statistics
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / "convert")]
from port_common import ROOT, read_json, timestamp, write_json


HARNESS = r"""package org.majiro.player;
import java.io.*;
import java.lang.management.ManagementFactory;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import com.sun.management.ThreadMXBean;
public final class EngineStreamChecks {
  static int checks;
  static volatile long sink;
  static void check(boolean value,String name) {
    ++checks;if(!value)throw new AssertionError(name);
  }
  static void equal(String[] expected,String[] actual,String name) {
    check(Arrays.equals(expected,actual),name+" expected="+Arrays.toString(expected)+" actual="+Arrays.toString(actual));
  }
  static int i32(byte[] b,int at) {
    return (b[at]&255)|(b[at+1]&255)<<8|(b[at+2]&255)<<16|(b[at+3]&255)<<24;
  }
  static void prefixes(byte[] input,int sample) {
    TreeSet<Integer> lengths=new TreeSet<Integer>();
    for(int n=0;n<=Math.min(512,input.length);++n)lengths.add(n);
    for(int n=1;n<16;++n)lengths.add(Math.max(0,input.length-n));
    int pe=input.length>=64?i32(input,60):-1;
    if(pe>=0&&pe+24<input.length) {
      int section=pe+24+((input[pe+20]&255)|(input[pe+21]&255)<<8);
      int count=(input[pe+6]&255)|(input[pe+7]&255)<<8;
      for(int n:new int[]{pe,pe+4,pe+24,section,section+count*40})
        for(int delta=-2;delta<=2;++delta)if(n+delta>=0&&n+delta<=input.length)lengths.add(n+delta);
      for(int n=0;n<count&&section+40*n+40<=input.length;++n) {
        int at=section+40*n,raw=i32(input,at+20),size=i32(input,at+16);
        for(long point:new long[]{raw,(long)raw+size})for(int delta=-2;delta<=2;++delta)
          if(point+delta>=0&&point+delta<=input.length)lengths.add((int)point+delta);
      }
    }
    for(int length:lengths) {
      byte[] exact=Arrays.copyOf(input,length);
      String[] reference=EngineFeaturesBefore.from(exact);
      equal(reference,EngineFeatures.from(input,length),"prefix "+sample+":"+length);
    }
  }
  static final class Chunked extends InputStream {
    final byte[] data;int at,calls;boolean closed;
    Chunked(byte[] bytes){data=bytes;}
    public int read(){return at<data.length?data[at++]&255:-1;}
    public int read(byte[] out,int offset,int size) {
      if(++calls%7==0)return 0;
      int n=Math.min(Math.min(size,17),data.length-at);
      if(n==0)return -1;
      System.arraycopy(data,at,out,offset,n);at+=n;return n;
    }
    public void close(){closed=true;}
  }
  static final class Zeroes extends InputStream {
    final long length;long at;boolean closed;
    Zeroes(long count){length=count;}
    public int read(){if(at>=length)return -1;++at;return 0;}
    public int read(byte[] out,int offset,int size) {
      if(at>=length)return -1;int n=(int)Math.min(size,length-at);
      Arrays.fill(out,offset,offset+n,(byte)0);at+=n;return n;
    }
    public void close(){closed=true;}
  }
  static byte[] beforeRead(byte[] input,byte[] buffer)throws IOException {
    ByteArrayOutputStream bytes=new ByteArrayOutputStream();
    InputStream stream=new ByteArrayInputStream(input);int count;long length=0;
    while((count=stream.read(buffer))!=-1) {
      length+=count;if(length>128L*1024*1024)throw new IOException("limit");
      bytes.write(buffer,0,count);
    }
    return bytes.toByteArray();
  }
  static long suite(List<byte[]> inputs,boolean after,boolean parse)throws IOException {
    long result=0;byte[] buffer=after?null:new byte[65536];
    for(byte[] input:inputs) {
      if(after) {
        EngineFeatures.EngineInput data=EngineFeatures.readStream(new ByteArrayInputStream(input));
        result+=parse?data.features().length:data.size();
      } else {
        byte[] data=beforeRead(input,buffer);
        result+=parse?EngineFeaturesBefore.from(data).length:data.length;
      }
    }
    sink=result;return result;
  }
  public static void main(String[] args)throws Exception {
    List<byte[]> inputs=new ArrayList<byte[]>();
    for(String line:Files.readAllLines(Paths.get(args[0]),StandardCharsets.UTF_8)) {
      byte[] input=Files.readAllBytes(Paths.get(line));inputs.add(input);
      String[] reference=EngineFeaturesBefore.from(input);
      equal(reference,EngineFeatures.from(input),"real byte array");
      ByteArrayInputStream stream=new ByteArrayInputStream(input);
      equal(reference,EngineFeatures.fromStream(stream),"real stream");
      check(stream.available()==0,"real EOF");
      byte[] capacity=Arrays.copyOf(input,input.length+65536);
      Arrays.fill(capacity,input.length,capacity.length,(byte)0x66);
      equal(reference,EngineFeatures.from(capacity,input.length),"real poisoned capacity");
      prefixes(input,inputs.size());
      System.out.println("FEATURE "+String.join(",",reference));
    }
    byte[] input=inputs.get(0);
    Chunked shortReads=new Chunked(input);
    equal(EngineFeaturesBefore.from(input),EngineFeatures.fromStream(shortReads),"short and zero reads");
    check(!shortReads.closed,"stream ownership");
    equal(new String[0],EngineFeatures.from(null),"legacy null remains unambiguous");
    equal(new String[0],EngineFeatures.fromStream(new ByteArrayInputStream(new byte[0])),"empty stream");
    try {EngineFeatures.fromStream(null);throw new AssertionError("null stream accepted");}
    catch(IOException expected){check(true,"null stream");}
    for(int bad:new int[]{-1,input.length+1}) {
      try {EngineFeatures.from(input,bad);throw new AssertionError("invalid length");}
      catch(IllegalArgumentException expected){check(true,"invalid effective length");}
    }
    try {EngineFeatures.from(null,1);throw new AssertionError("invalid null length");}
    catch(IllegalArgumentException expected){check(true,"invalid null length");}
    final IOException failure=new IOException("intentional read failure");
    final boolean[] closed={false};
    InputStream broken=new InputStream(){
      int calls;
      public int read()throws IOException{throw failure;}
      public int read(byte[] out,int offset,int size)throws IOException {
        if(calls++>0)throw failure;System.arraycopy(input,0,out,offset,17);return 17;
      }
      public void close(){closed[0]=true;}
    };
    try {EngineFeatures.fromStream(broken);throw new AssertionError("read failure swallowed");}
    catch(IOException expected){check(expected==failure,"read exception preserved");}
    check(!closed[0],"failed stream remains caller owned");
    byte[] bait="MajiroObjX1.000\0MajiroSavV1.105\0".getBytes(StandardCharsets.US_ASCII);
    byte[] padded=new byte[128+input.length+bait.length];
    System.arraycopy(bait,0,padded,0,bait.length);
    System.arraycopy(input,0,padded,128,input.length);
    equal(new String[0],EngineFeatures.from(padded,128),"embedded PE outside EOF ignored");
    Arrays.fill(padded,0,128,(byte)0);
    equal(new String[0],EngineFeatures.from(padded,128),"marker outside EOF ignored");
    // Reflect the bounded decoder so spare prefix/ModRM/SIB bytes cannot turn
    // a logically truncated instruction into a recognized instruction.
    Class<?> pe=Class.forName("org.majiro.player.EngineFeatures$PeCode");
    java.lang.reflect.Constructor<?> constructor=pe.getDeclaredConstructor(byte[].class,int.class,long.class,int[][].class);
    constructor.setAccessible(true);
    java.lang.reflect.Method decode=pe.getDeclaredMethod("length",int.class);decode.setAccessible(true);
    for(byte[] code:new byte[][]{{0x66,0x66,0x66,0x66,(byte)0x90},{0x0f,(byte)0x84,0,0,0,0},{(byte)0x8b,4,0x25,0,0,0,0}})
      for(int length=1;length<code.length;++length) {
        Object parser=constructor.newInstance(code,length,0L,new int[0][]);
        check(((Integer)decode.invoke(parser,0))==0,"truncated instruction "+length);
      }
    final long limit=128L*1024*1024;
    Zeroes exact=new Zeroes(limit);
    EngineFeatures.EngineInput exactData=EngineFeatures.readStream(exact);
    check(exactData.size()==limit&&exact.at==limit,"exact 128 MiB accepted");
    equal(new String[0],exactData.features(),"exact limit parse");
    check(!exact.closed,"limit stream ownership");
    exactData=null;System.gc();
    Zeroes oversized=new Zeroes(limit+1);
    try {EngineFeatures.readStream(oversized);throw new AssertionError("oversized stream accepted");}
    catch(IOException expected){check(oversized.at==limit+1&&!oversized.closed,"over limit rejected at first extra byte");}
    System.gc();
    ThreadMXBean bean=(ThreadMXBean)ManagementFactory.getThreadMXBean();
    check(bean.isThreadAllocatedMemorySupported(),"allocation counters supported");
    bean.setThreadAllocatedMemoryEnabled(true);long thread=Thread.currentThread().getId();
    for(boolean parse:new boolean[]{false,true}) {
      for(int warm=0;warm<5;++warm){suite(inputs,false,parse);suite(inputs,true,parse);}
      for(int round=0;round<Integer.parseInt(args[1]);++round)
        for(int order=0;order<2;++order) {
          boolean after=((round+order)&1)!=0;
          long allocated=bean.getThreadAllocatedBytes(thread),start=System.nanoTime();
          long result=suite(inputs,after,parse);long elapsed=System.nanoTime()-start;
          allocated=bean.getThreadAllocatedBytes(thread)-allocated;
          System.out.println("MEASURE "+(parse?"read_and_parse":"read_only")+" "+(after?"after":"before")+" "+allocated+" "+elapsed+" "+result);
        }
    }
    System.out.println("CHECKS "+checks);
  }
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, default=ROOT / "archive/2026-12/20261203_performance_p0/before_exe_stream/psp/player/android/src/org/majiro/player/EngineFeatures.java")
    parser.add_argument("--rounds", type=int, default=11)
    args = parser.parse_args()
    folder = ROOT / "archive/2026-12/20261203_performance_p0" / (timestamp().replace(":", "").replace("+", "_") + "_engine_stream")
    folder.mkdir(parents=True, exist_ok=False)
    classes = folder / "classes"
    classes.mkdir()
    feature = ROOT / "player/android/src/org/majiro/player/EngineFeatures.java"
    mirror = ROOT.parents[1] / "unified-launcher/engine-majiro/src/main/java/org/majiro/player/EngineFeatures.java"
    assert feature.read_bytes() == mirror.read_bytes(), "Majiro engine source mirror differs"
    before = folder / "EngineFeaturesBefore.java"
    before.write_bytes(args.baseline.read_bytes().replace(b"EngineFeatures", b"EngineFeaturesBefore"))
    harness = folder / "EngineStreamChecks.java"
    harness.write_text(HARNESS, encoding="utf8")
    samples = [{"sample": row["sample"], "path": row["path"]} for row in read_json(ROOT / "reports/opcode_dispatch.json")["samples"]]
    wrapper = read_json(ROOT / "reports/happy_wrapper_recovery.json")
    samples += [{"sample": "happy_original_container", "path": wrapper["original_container"]},
                {"sample": "happy_initialized_reference", "path": wrapper["initialized_reference"]}]
    listing = folder / "inputs.txt"
    listing.write_text("\n".join(row["path"] for row in samples) + "\n", encoding="utf8")
    java = Path(read_json(ROOT / "reports/android_toolchain.json")["java"]) / "bin"

    def command(name, argv, timeout=120):
        result = subprocess.run(argv, capture_output=True, timeout=timeout)
        (folder / (name + ".log")).write_bytes(result.stdout + result.stderr)
        assert result.returncode == 0, (name, result.stderr.decode("utf8", "replace"))
        return result.stdout.decode("utf8").splitlines()

    try:
        command("compile", [str(java / "javac.exe"), "-encoding", "UTF-8", "-d", str(classes), str(feature), str(before), str(harness)])
        lines = command("measurement", [str(java / "java.exe"), "-Xms64m", "-Xmx768m", "-Dfile.encoding=UTF-8", "-cp", str(classes),
                                       "org.majiro.player.EngineStreamChecks", str(listing), str(args.rounds)], timeout=240)
        features = [line[8:] for line in lines if line.startswith("FEATURE ")]
        assert len(features) == len(samples)
        for row, hints in zip(samples, features):
            row.update(bytes=Path(row["path"]).stat().st_size, hints=hints.split(",") if hints else [])
        measurements = {}
        for scope in ("read_only", "read_and_parse"):
            measurements[scope] = {}
            for name in ("before", "after"):
                rows = [line.split() for line in lines if line.startswith("MEASURE " + scope + " " + name + " ")]
                assert len(rows) == args.rounds
                measurements[scope][name] = {
                    "allocated_bytes": [int(row[3]) for row in rows],
                    "round_ms": [int(row[4]) / 1e6 for row in rows],
                    "median_allocated_bytes": statistics.median(int(row[3]) for row in rows),
                    "median_ms": statistics.median(int(row[4]) / 1e6 for row in rows),
                }
            old, new = measurements[scope]["before"], measurements[scope]["after"]
            measurements[scope]["allocation_reduction_bytes"] = old["median_allocated_bytes"] - new["median_allocated_bytes"]
            measurements[scope]["allocation_reduction_percent"] = (1 - new["median_allocated_bytes"] / old["median_allocated_bytes"]) * 100
            measurements[scope]["median_time_reduction_percent"] = (1 - new["median_ms"] / old["median_ms"]) * 100
        report = {
            "status": "passed", "timestamp": timestamp(),
            "checks": int(next(line[7:] for line in lines if line.startswith("CHECKS "))),
            "sample_count": len(samples), "input_bytes": sum(row["bytes"] for row in samples),
            "samples": samples, "rounds": args.rounds, "measurements": measurements,
            "ordered_hints_exactly_equal": True, "short_reads_and_zero_reads": True,
            "read_error_identity_preserved": True, "effective_length_and_poisoned_capacity_checked": True,
            "exact_128_mib_and_oversized_checked": True, "caller_stream_ownership_preserved": True,
            "source_sha256": hashlib.sha256(feature.read_bytes()).hexdigest(),
            "baseline_sha256": hashlib.sha256(args.baseline.read_bytes()).hexdigest(),
            "source_mirror_equal": True, "evidence": str(folder.relative_to(ROOT)),
            "scope": "Windows JDK 17 ThreadMXBean allocations and elapsed time on preloaded real EXEs, including old shared scratch-buffer behavior. File I/O excluded; no Android latency or FPS claim.",
            "device_accessed": False, "persistent_cache_introduced": False,
        }
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/engine_stream_performance.json", report)
        print(json.dumps({key: report[key] for key in ("status", "checks", "sample_count", "input_bytes", "measurements")}, indent=2))
    finally:
        generated = list(classes.rglob("*.class"))
        for path in generated:
            path.unlink()
        for path in sorted(classes.rglob("*"), key=lambda path: len(path.parts), reverse=True):
            if path.is_dir():
                path.rmdir()
        classes.rmdir()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
