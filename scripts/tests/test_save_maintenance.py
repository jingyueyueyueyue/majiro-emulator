"""Production Android-policy GC: growth, foreign/shared roots and fault safety."""
from __future__ import annotations
import argparse
from collections import Counter
import hashlib
import importlib
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, timestamp, write_json


class Fixture:
    def __init__(self, runtime="lua51", source=None):
        self.lua=importlib.import_module("lupa."+runtime).LuaRuntime(unpack_returned_tuples=True)
        self.source=source or ROOT/"player/runtime"
        self.codec=self.module("majiro_codec.lua")
        self.stores=self.module("majiro_store.lua")
        self.collector=self.module("majiro_store_gc.lua")
        self.files={};self.calls=Counter();self.deleted=[];self.pending=[]
        self.fail_index=False;self.fail_delete=False;self.token=0;self.cursor=0;self.block_token=False

    def module(self,name):return self.lua.execute((self.source/name).read_text(encoding="utf8"))
    def encode(self,value):return self.codec["encode"](self.lua.table_from(value,recursive=True))
    def store(self,identity="a"*64):
        return self.stores["new"](self.codec,self.host,identity,self.lua.table(),
                                  self.lua.table_from({"partition_foreign":True}))
    def attach(self,store):
        gc=self.collector["new"](store,self.host,None);store["maintenance"]=gc;return gc
    def host(self,request):
        if request.startswith("sha256\n"):
            return "OK "+hashlib.sha256(request[7:].encode()).hexdigest()
        head,_,body=request.partition("\n");op,_,name=head.partition(" ");self.calls[op]+=1
        if op=="save_read":return "OK data\n"+self.files[name] if name in self.files else "OK absent"
        if op=="save_exists":return "OK "+str(int(name in self.files))
        if op=="save_write":
            if self.fail_index and name.endswith(".mjs"):raise IOError("injected publication failure")
            self.files[name]=body;return "OK"
        if op=="save_delete":self.deleted.append(name);self.files.pop(name,None);return "OK"
        if op=="save_gc_begin":
            self.token+=1;self.pending=[];self.cursor=0;return "OK "+str(self.token)
        if op=="save_gc_close":return "OK"
        if name!=str(self.token) or self.block_token:raise IOError("stale maintenance snapshot")
        if op=="save_gc_indexes":
            return "OK done\n"+"".join(k+"\n" for k in sorted(self.files) if k.endswith(".mjs"))
        if op=="save_gc_check":return "OK"
        if op=="save_gc_pack":return "OK 0"
        if op=="save_gc_next":
            if not self.pending:self.pending=[k for k in self.files if k.endswith((".mjb",".png"))];self.cursor=0
            batch=self.pending[self.cursor:self.cursor+128];self.cursor+=128
            return "OK "+("done" if self.cursor>=len(self.pending) else "more")+"\n"+"".join(k+"\n" for k in batch)
        if op=="save_gc_delete":
            if self.fail_delete:raise IOError("injected deletion failure")
            count=total=0
            for key in body.splitlines():
                if key in self.files:
                    total+=len(self.files.pop(key).encode());count+=1;self.deleted.append(key)
            return f"OK {count} {total}"
        raise AssertionError(request)
    def slot(self,store,label,shared=None):
        snapshot=store["put"](store,self.encode({"label":label,"state":"v"*2000}))
        graphic=shared or store["put"](store,self.encode("batch\n"+label+"p"*8000))
        thumbnail="thumb_"+hashlib.sha256(label.encode()).hexdigest()+".png"
        self.files[thumbnail]="PNG "+label
        return self.lua.table_from({"snapshot":snapshot,"graphics":self.lua.table_from([graphic]),
                                    "thumbnail":thumbnail})
    def commit(self,store,index):store["commit"](store,index)
    def steps(self,gc,maximum=10000):
        for i in range(maximum):
            gc["step"](gc)
            if gc["phase"]=="blocked":return i+1
            if gc["phase"]=="ready" and not list(gc["queue"].keys()):return i+1
        raise AssertionError("maintenance did not finish")
    def check(self,store):
        cold=self.store(store["identity"]);index=cold["load_index"](cold)
        for slot in index["slots"].values():
            cold["get"](cold,slot["snapshot"])
            for obj in slot["graphics"].values():cold["get"](cold,obj)
            assert slot["thumbnail"] in self.files
        return index


def run_runtime(runtime,source):
    checks=[]
    f=Fixture(runtime,source);a=f.store();idx=a["load_index"](a)
    for i in range(128):
        idx["profile"]=f.lua.table_from({"read":"x"*(1000+i),"marker":i});f.commit(a,idx)
    before=len(f.files);gc=f.attach(a);steps=f.steps(gc)
    assert gc["phase"]=="ready" and len(f.files)==2 and gc["deleted_files"]==127
    for i in range(256):
        idx["profile"]["marker"]=i;f.commit(a,idx);gc["step"](gc)
    f.steps(gc);assert len(f.files)==2
    checks.append({"case":"existing profile leak reclaimed and future growth bounded","before_files":before,
                   "after_files":len(f.files),"maintenance_steps":steps})
    # Foreign partitions own shared chunks and must survive same-directory GC.
    f=Fixture(runtime,source);a=f.store();ia=a["load_index"](a)
    shared=a["put"](a,f.encode("shared pixels"));ia["slots"]["one"]=f.slot(a,"foreign",shared);f.commit(a,ia)
    old=dict(f.files);b=f.store("b"*64);ib=b["load_index"](b)
    ib["slots"]["two"]=f.slot(b,"current",shared);f.commit(b,ib)
    gc=f.attach(b);f.steps(gc)
    for i in range(80):
        ib["slots"]["two"]=f.slot(b,str(i),shared);f.commit(b,ib);gc["step"](gc)
    f.steps(gc)
    assert all(f.files[k]==v for k,v in old.items())
    f.check(a);f.check(b)
    latest=ib["slots"]["two"];ib["slots"]["two"]=None;f.commit(b,ib);f.steps(gc)
    assert shared["parts"][1]+".mjb" in f.files and latest["thumbnail"] not in f.files
    f.check(a);f.check(b)
    checks.append({"case":"foreign partition, shared pixels, overwritten slots and thumbnails remain safe"})
    f=Fixture(runtime,source);a=f.store();shared=a["put"](a,f.encode("reused after eviction"))
    key=shared["parts"][1]+".mjb";del f.files[key]
    reused=a["put"](a,f.encode("reused after eviction"))
    assert key in f.files and a["get"](a,reused)==f.encode("reused after eviction")
    checks.append({"case":"verified chunk cache still checks existence before reusing an evicted object"})
    # A failed publication leaves unreferenced chunks; no rollback deletion.
    f=Fixture(runtime,source);a=f.store();idx=a["load_index"](a);idx["slots"]["one"]=f.slot(a,"valid");f.commit(a,idx)
    gc=f.attach(a);f.steps(gc);original=dict(f.files)
    f.fail_index=True;idx["slots"]["one"]=f.slot(a,"unpublished")
    try:f.commit(a,idx)
    except IOError:pass
    else:raise AssertionError("publication fault was ignored")
    gc["step"](gc);assert all(f.files[k]==v for k,v in original.items());f.check(a)
    f.fail_index=False;cold=f.store();cold["load_index"](cold);gc=f.attach(cold);f.steps(gc)
    assert f.files==original
    checks.append({"case":"power loss retains published slot and later launch reclaims abandoned publications"})
    # Yield during validation, publish a new active index, then continue GC.
    f=Fixture(runtime,source);a=f.store();idx=a["load_index"](a);idx["slots"]["one"]=f.slot(a,"start");f.commit(a,idx)
    gc=f.attach(a)
    for i in range(32):
        idx["slots"]["one"]=f.slot(a,"live"+str(i));f.commit(a,idx);gc["step"](gc)
    f.steps(gc);assert gc["phase"]=="ready";f.check(a)
    # A new cold pass collects conservatively pinned intermediate objects.
    a=f.store();a["load_index"](a);gc=f.attach(a);f.steps(gc);f.check(a)
    checks.append({"case":"commits during incremental marking protect the newest active graph"})
    for fault in ("foreign_index","missing_chunk","corrupt_chunk","missing_thumbnail","unknown_schema","sparse_graphics"):
        f=Fixture(runtime,source);a=f.store();idx=a["load_index"](a)
        slot=f.slot(a,"stable");idx["slots"]["one"]=slot
        if fault=="sparse_graphics":slot["graphics"][2]=slot["graphics"][1];slot["graphics"][1]=None
        if fault=="unknown_schema":idx["schema"]=2
        if fault in ("sparse_graphics","unknown_schema"):
            # Seed malformed legacy data without passing through the new collector.
            pass
        f.commit(a,idx)
        if fault=="foreign_index":f.files["index_"+"b"*64+".mjs"]="broken"
        if fault=="missing_chunk":del f.files[slot["snapshot"]["parts"][1]+".mjb"]
        if fault=="corrupt_chunk":f.files[slot["snapshot"]["parts"][1]+".mjb"]="broken"
        if fault=="missing_thumbnail":del f.files[slot["thumbnail"]]
        # Additional unreachable data must remain when any root is invalid.
        f.files["d"*64+".mjb"]="candidate";before=dict(f.files)
        gc=f.attach(a);f.steps(gc)
        assert gc["phase"]=="blocked" and f.files==before and not f.deleted,fault
    checks.append({"case":"six corrupt/missing/unknown index graph cases stop all deletion"})
    for fault in ("delete","snapshot_change"):
        f=Fixture(runtime,source);a=f.store();idx=a["load_index"](a);f.commit(a,idx)
        f.files["e"*64+".mjb"]="candidate";before=dict(f.files)
        gc=f.attach(a)
        if fault=="delete":f.fail_delete=True
        else:f.block_token=True
        f.steps(gc);assert gc["phase"]=="blocked" and f.files==before
    checks.append({"case":"host deletion errors and stale snapshots stop maintenance without failing gameplay"})
    # No published index means no authority to delete orphan-looking files.
    f=Fixture(runtime,source);a=f.store();a["load_index"](a);f.files["f"*64+".mjb"]="lost index"
    gc=f.attach(a)
    for _ in range(8):gc["step"](gc)
    assert gc["phase"]=="waiting" and len(f.files)==1
    checks.append({"case":"unindexed data is retained"})
    # Native readmark bitmap leaves share small immutable pages. GC must keep
    # every page of every partition while replacing only the dirty page.
    f=Fixture(runtime,source)
    policy=f.lua.table_from({'partition_foreign':True,'progress_codec':f.module('majiro_progress.lua')})
    make=lambda:f.stores['new'](f.codec,f.host,'a'*64,f.lua.table(),policy)
    a=make();idx=a['load_index'](a)
    profile=f.lua.eval('''function()
      local lines={};for i=1,10000 do lines['source:'..i]=true end
      return {progress={read={},lines=lines,pictures={}},settings={volume=500}}
    end''')()
    idx['profile']=profile;f.commit(a,idx)
    gc=f.attach(a);f.steps(gc)
    before=len(f.files)
    for i in range(10001,10041):
        key='source:'+str(i);profile['progress']['lines'][key]=True
        delta=f.lua.table_from({'progress':{'lines':{key:True}}},recursive=True)
        a['commit_profile'](a,profile,delta);gc['step'](gc)
    f.steps(gc)
    cold=make();loaded=cold['load_index'](cold)
    assert loaded['profile']['progress']['lines']['source:10040']
    assert len(f.files)==before and gc['phase']=='ready'
    checks.append({'case':'bundled native readmark updates cold-load and GC without file growth',
                   'updates':40,'stable_files':len(f.files)})
    return {"runtime":runtime,"checks":checks,"status":"passed"}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime",type=Path,default=ROOT/"player/runtime")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args();folder=archive_dir("save_maintenance_checks")
    report={"status":"running","timestamp":timestamp(),"runtime_source":str(args.runtime),
            "device_accessed":False,"evidence":str(folder),"runtimes":[]}
    try:
        for runtime in ("lua51","luajit21"):
            report["runtimes"].append(run_runtime(runtime,args.runtime))
        toolchain=json.loads((ROOT/"reports/android_toolchain.json").read_text(encoding="utf8"))
        java=Path(toolchain["java"])/"bin";classes=folder/"java";classes.mkdir()
        commands=[
            [java/"javac.exe","-encoding","UTF-8","-d",classes,
             ROOT/"player/android/src/org/majiro/player/SaveObjectCatalog.java",
             ROOT/"player/android/src/org/majiro/player/SaveChunkIO.java",
             ROOT/"scripts/tests/SaveChunkIOChecks.java",
             ROOT/"scripts/tests/SaveObjectCatalogChecks.java"],
            [java/"java.exe","-cp",classes,"org.majiro.player.SaveObjectCatalogChecks",folder/"files"]]
        for i,command in enumerate(commands):
            result=subprocess.run(list(map(str,command)),capture_output=True,timeout=120)
            (folder/f"java_{i}.log").write_bytes(result.stdout+result.stderr)
            assert result.returncode==0,str(folder/f"java_{i}.log")
        result=subprocess.run([str(java/"java.exe"),"-cp",str(classes),"org.majiro.player.SaveChunkIOChecks",str(folder/"chunks")],capture_output=True,timeout=120)
        (folder/"chunk_io.log").write_bytes(result.stdout+result.stderr)
        assert result.returncode==0,str(folder/"chunk_io.log")
        json_jar=ROOT/"references/player/testing-json/json-20240303.jar"
        android_jar=Path(toolchain["sdk"])/"platforms/android-36/android.jar"
        classpath=str(classes)+";"+str(json_jar)+";"+str(android_jar)
        commands=[
            [java/"javac.exe","-encoding","UTF-8","-cp",classpath,"-d",classes,
             ROOT/"player/android/src/org/majiro/player/PspSavedataStore.java",
             ROOT/"scripts/tests/PspSavedataChunkChecks.java"],
            [java/"java.exe","-cp",classpath,"org.majiro.player.PspSavedataChunkChecks",folder/"psp_files"]]
        for i,command in enumerate(commands):
            result=subprocess.run(list(map(str,command)),capture_output=True,timeout=120)
            (folder/f"psp_chunks_{i}.log").write_bytes(result.stdout+result.stderr)
            assert result.returncode==0,str(folder/f"psp_chunks_{i}.log")
        report.update(status="passed",java_filesystem_checks=True,compressed_chunk_checks=True)
    finally:
        write_json(folder/"report.json",report)
        write_json(args.output or ROOT/"reports/save_maintenance_tests.json",report)
    print(json.dumps(report,ensure_ascii=True));return 0


if __name__=="__main__":raise SystemExit(main())
