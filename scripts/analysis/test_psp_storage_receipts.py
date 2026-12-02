"""Check PSP commit receipts against real atomic profile writes and failures."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile
from psp_allocation_probe import probe
from lupa.lua51 import LuaRuntime

ROOT=Path(__file__).resolve().parents[2]


def verify():
    lua=LuaRuntime(unpack_returned_tuples=True)
    cache={};loaded={}
    def module(name):
        if name not in cache:
            path=ROOT/("player/"+name if name.startswith("runtime/") else name)
            if name=="scripts/tile_ai.lua":
                path=ROOT/"player/tables/tile_ai.lua"
            elif name in {"resources/scripts/opcodes.lua","resources/scripts/syscall_names.lua"}:
                path=ROOT/"player/tables"/Path(name).name
            raw=path.read_bytes();loaded[str(path)]=hashlib.sha256(raw).hexdigest()
            cache[name]=lua.execute(raw.decode("utf-8"))
        return cache[name]
    writes=[];failure={"index":False,"capacity":False,"cleanup":False};allocations=[]
    with tempfile.TemporaryDirectory(prefix="majiro-psp-storage-") as temporary:
        directory=Path(temporary)
        def storage(request):
            if request.startswith("psp_allocation_probe\n"):return probe(directory,request,allocations)
            if request.startswith("sha256\n"):
                return "OK "+hashlib.sha256(request[7:].encode("utf-8")).hexdigest()
            if request=="save_capacity":
                return "ERR capacity unavailable" if failure["capacity"] else "OK "+str(shutil.disk_usage(directory).free)
            header,_,body=request.partition("\n")
            action,_,name=header.partition(" ")
            if Path(name).name!=name or not name: raise ValueError("Storage path escaped test directory")
            path=directory/name
            if action=="save_exists":return "OK "+str(int(path.is_file()))
            if action=="save_read":return "OK data\n"+path.read_text(encoding="utf-8") if path.is_file() else "OK absent"
            if action=="save_delete":
                if failure["cleanup"]:raise OSError("Injected post-publication cleanup failure")
                path.unlink(missing_ok=True);return "OK"
            if action=="save_write":
                if failure["index"] and name=="index.mjs":raise OSError("Injected actual index publication failure")
                pending=path.with_name(path.name+".writing")
                with pending.open("wb") as stream:
                    stream.write(body.encode("utf-8"));stream.flush();os.fsync(stream.fileno())
                pending.replace(path);writes.append(name);return "OK"
            raise ValueError("Unexpected storage command:"+request)
        codec=module("runtime/majiro_codec.lua")
        store_module=module("runtime/majiro_store.lua")
        store=store_module.new(codec,storage,"a"*64)
        options=lua.table_from({"names":lua.execute((ROOT/"player/tables/syscall_names.lua").read_text(encoding="utf-8")),
            "modules":module,"width":480,"height":272,"now":lambda:0,"store":store,"storage":storage,
            "source_identity":"a"*64})
        for key in ("environment","resource_names","image_metadata","movies","config_files","config_lines"):
            options[key]=lua.table()
        system=module("runtime/majiro_syscalls.lua").new(options)
        vm=module("runtime/majiro_vm.lua").new(lua.table_from({"opcodes":lua.execute((ROOT/"player/tables/opcodes.lua").read_text(encoding="utf-8")),
            "syscall":system.invoke,"loader":lambda name:None}))
        extension=module("runtime/majiro_psp_storage.lua")
        def call(name,*args):return system.providers[extension.hashes[name]](vm,lua.table_from(args))
        vm.globals[0][123]=111;system.state.persist_dirty=True
        system.saves.flush(vm)
        stock_index=(directory/"index.mjs").read_bytes()
        assert call("manual")==0
        vm.globals[0][123]=456;system.state.persist_dirty=True
        system.saves.flush(vm)
        assert system.state.persist_dirty and (directory/"index.mjs").read_bytes()==stock_index
        first=call("commit")
        assert first==1 and call("receipt",first,0)==1 and not system.state.persist_dirty
        old_index=(directory/"index.mjs").read_bytes()
        recovered_store=store_module.new(codec,storage,"a"*64)
        recovered=recovered_store.load_index(recovered_store)
        assert recovered.profile.persistent_globals[123]==456
        assert call("begin",123,124,125)==0
        vm.globals[0][123]=789;vm.globals[0][999]=321;failure["index"]=True
        second=call("commit")
        assert second==2 and call("receipt",second,0)==-1 and system.state.persist_dirty
        assert "publication failure" in call("receipt",second,1)
        assert (directory/"index.mjs").read_bytes()==old_index
        assert vm.globals[0][123]==456 and vm.globals[0][999]==321
        assert call("receipt",first,0)==-2
        failure["index"]=False
        system.saves.flush(vm)
        assert system.state.persist_dirty and (directory/"index.mjs").read_bytes()==old_index
        assert call("begin",123,124,125)==0
        vm.globals[0][123]=789
        third=call("commit")
        assert third==3 and call("receipt",third,0)==1 and call("receipt",second,0)==-2
        reopened=store_module.new(codec,storage,"a"*64)
        assert reopened.load_index(reopened).profile.persistent_globals[123]==789
        assert call("begin",123,124,125)==0
        vm.globals[0][123]=987
        assert call("abort")==0 and vm.globals[0][123]==789 and vm.globals[0][999]==321
        # An index can already be durable when deletion of obsolete chunks
        # fails. Restore from the committed store, not a fictitious old disk.
        assert call("begin",123,124,125)==0
        vm.globals[0][123]=1001;failure["cleanup"]=True
        fourth=call("commit")
        assert fourth==4 and call("receipt",fourth,0)==-1 and vm.globals[0][123]==1001
        actual=store_module.new(codec,storage,"a"*64)
        assert actual.load_index(actual).profile.persistent_globals[123]==1001
        failure["cleanup"]=False
        size_api=module("runtime/majiro_psp_capacity.lua").hashes
        size_gen=system.providers[size_api.sizes](vm,lua.table_from([123,124,125,74296,1]))
        def sizefield(field):return system.providers[size_api.receipt](vm,lua.table_from([size_gen,field]))
        assert sizefield(0)==1 and sizefield(2)==allocations[-1]["required_clusters"]
        assert sizefield(3)==allocations[-1]["free_clusters"]
        assert sizefield(6)=="target-profile-upper-bound-v1"and sizefield(7)>0
        assert len(bytes.fromhex(sizefield(4)))==8 and all(r["cleaned"]for r in allocations)
        capacity=call("capacity")
        assert isinstance(capacity,str) and capacity.isdecimal() and int(capacity)>0
        failure["capacity"]=True
        try:call("capacity")
        except Exception as error:assert "capacity query failed" in str(error)
        else:raise AssertionError("Failed actual space query was accepted")
        files=len(list(directory.iterdir()))
    changed=[name for name,before in loaded.items() if hashlib.sha256(Path(name).read_bytes()).hexdigest()!=before]
    return {"schema":1,"status":"passed","actual_atomic_writes":len(writes),"save_files_reopened":files,
        "commit_generations":4,"successful_receipts":2,"failed_publications":1,"post_publication_cleanup_errors":1,"stale_generations_rejected":2,
        "stock_automatic_flush_preserved":True,"manual_mode_blocks_periodic_and_exit_flush":True,
        "failed_native_request_not_retried_by_background_flush":True,
        "failed_profile_keys_restored_to_committed_values":True,
        "unrelated_dirty_globals_preserved":True,"explicit_abort_releases_transaction":True,
        "post_publication_error_uses_actual_new_committed_profile":True,
        "target_allocation_policy":allocations,"target_policy_is_not_psp_firmware_formula":True,
        "actual_disk_space_query":True,"failed_capacity_query_rejected":True,
        "loaded_module_sha256_at_start":loaded,"changed_during_verification":changed,"cache_eligible":not changed,
        "source_sha256":{path:hashlib.sha256((ROOT/path).read_bytes()).hexdigest() for path in
            ("player/runtime/majiro_psp_storage.lua","player/runtime/majiro_save.lua","player/runtime/majiro_store.lua","scripts/analysis/test_psp_storage_receipts.py")},
        "limits":["Real local disk with fsync/replace; Android Java transport still requires its build/device verification",
            "Host extension receipt acknowledges synchronous target profile publication; it does not synthesize PSP utility mode8 values"],
        "temporary_directory_removed":True,"stock_majiro_syscall":False}


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out",type=Path)
    result=verify();data=json.dumps(result,indent=2)+"\n"
    target=parser.parse_args().out
    if target:target.write_text(data,encoding="utf-8")
    print(data,end="")
    return result


if __name__=="__main__":main()
