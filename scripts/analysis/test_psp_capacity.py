"""Exercise production Android allocation validation and compile real API use."""
from __future__ import annotations
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[2]
STUBS={
"android/os/StatFs.java":'''package android.os;public class StatFs{public static long available=100000;public StatFs(String path){}public long getBlockSizeLong(){return 4096;}public long getAvailableBlocksLong(){return available;}}''',
"android/system/ErrnoException.java":'''package android.system;public class ErrnoException extends Exception{public final int errno;public ErrnoException(String fn,int n){super(fn);errno=n;}}''',
"android/system/OsConstants.java":'''package android.system;public class OsConstants{public static final int O_RDONLY=0,ENOSPC=28;}''',
"android/system/StructStat.java":'''package android.system;public class StructStat{public long st_blocks;}''',
"android/system/Os.java":'''package android.system;import java.io.*;import java.nio.file.*;public class Os{
 public static int synced,writtenFiles,nonzeroBytes;public static boolean failSync,sparse,noSpace;
 public static FileDescriptor open(String path,int flags,int mode){return new FileDescriptor();}
 public static void fsync(FileDescriptor fd)throws ErrnoException{synced++;if(noSpace){noSpace=false;android.os.StatFs.available=0;throw new ErrnoException("injected full",28);}if(failSync)throw new ErrnoException("injected sync",5);}
 public static void close(FileDescriptor fd){}
 public static StructStat stat(String path)throws IOException{File file=new File(path);StructStat s=new StructStat();
 if(file.isFile()){writtenFiles++;byte[] b=Files.readAllBytes(file.toPath());for(byte x:b)if(x!=0)nonzeroBytes++;s.st_blocks=sparse?0:((b.length+4095)/4096)*8;}
 else s.st_blocks=8;return s;}}'''
}

def main():
    directory=ROOT/"archive"/datetime.now().strftime("%Y-%m")
    directory.mkdir(parents=True,exist_ok=True)
    folder=Path(tempfile.mkdtemp(prefix="20261201_psp_capacity_java_",dir=directory))
    java=Path("C:/Program Files/Eclipse Adoptium/jdk-17.0.18.8-hotspot/bin")
    sdk=Path("D:/AndroidSDK-recovered")
    sources=[]
    for name,body in STUBS.items():
        path=folder/name;path.parent.mkdir(parents=True,exist_ok=True);path.write_text(body,encoding="ascii");sources.append(path)
    production=ROOT/"player/android/src/org/majiro/player/PspStorageCapacity.java"
    fixture=ROOT/"scripts/analysis/PspStorageCapacityChecks.java"
    classes=folder/"classes";classes.mkdir()
    commands=[("javac_fixture",[java/"javac.exe","-encoding","UTF-8","-source","8","-target","8","-d",classes,*sources,production,fixture]),
        ("jvm",[java/"java.exe","-cp",classes,"org.majiro.player.PspStorageCapacityChecks",folder/"store"]),
        ("android_api_javac",[java/"javac.exe","-encoding","UTF-8","-source","8","-target","8","-bootclasspath",
            os.pathsep.join(map(str,[sdk/"platforms/android-36/android.jar",sdk/"build-tools/36.0.0/core-lambda-stubs.jar"])),"-d",folder/"android",production])]
    checks=None
    for name,command in commands:
        result=subprocess.run(list(map(str,command)),capture_output=True,timeout=60)
        (folder/(name+".txt")).write_bytes(result.stdout+result.stderr)
        if result.returncode:raise RuntimeError(name+" failed:"+str(folder))
        if name=="jvm":checks=json.loads(result.stdout)["checks"]
    report={"status":"passed","checks":checks,"real_android_api_compile":True,"device_execution":False,
        "scope":"Production validation/cleanup and nonzero file writes; filesystem geometry/allocation/error fixtures are explicit Android stubs; real desktop allocation has independent evidence",
        "production_sha256":hashlib.sha256(production.read_bytes()).hexdigest(),"evidence":str(folder)}
    path=directory/"20261201_psp_capacity_java.json";path.write_text(json.dumps(report,indent=2)+"\n",encoding="ascii")
    print(json.dumps(report))

if __name__=="__main__":main()
