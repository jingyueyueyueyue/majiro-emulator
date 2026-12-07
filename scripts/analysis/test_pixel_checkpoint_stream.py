"""Large native/Android scenes, bounded export and real cold slot round trips."""
from importlib import import_module
from pathlib import Path
import hashlib
import json
import random
import struct
import sys

from PIL import Image
from native_pixels import Pixels
from player_paths import player_path
from test_screen_semantics import Portable

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'convert'))
from port_common import ROOT,archive_dir,timestamp,write_json


def stream(native):
    result=[];page=pixel=0;maximum=total=0
    while True:
        reply=native(f'checkpoint_export {page} {pixel}')
        header,body=reply.split('\n',1)
        ok,page,pixel=header.split();assert ok=='OK'
        page,pixel=int(page),int(pixel)
        maximum=max(maximum,len(reply));total+=len(body)
        assert len(reply)<55032
        at=0
        while at<len(body):
            end=body.index('\n',at);count=int(body[at:end]);at=end+1
            assert 0<count<55000 and at+count<=len(body)
            result.append(body[at:at+count]);at+=count
        if page==0:return result,maximum,total


def fixture(kind,native,files):
    lua=import_module('lupa.'+kind).LuaRuntime(unpack_returned_tuples=True)
    clock={'ms':0}
    def module(name):
        path=player_path(name)
        return lua.execute(path.read_text('utf8'))
    def host(request):
        if request.startswith('sha256\n'):
            return 'OK '+hashlib.sha256(request[7:].encode('utf8')).hexdigest()
        op,rest=request.split(' ',1);name,_,data=rest.partition('\n')
        if op=='save_exists':return 'OK '+str(int(name in files))
        if op=='save_read':return 'OK data\n'+files[name]if name in files else 'OK absent'
        if op=='save_write':
            assert len(data)<=60000;files[name]=data;return 'OK'
        if op=='save_delete':files.pop(name,None);return 'OK'
        raise AssertionError(op)
    codec=module('runtime/majiro_codec.lua')
    store=module('runtime/majiro_store.lua')['new'](codec,host,'a'*64)
    options=lua.table_from({'names':module('resources/scripts/syscall_names.lua'),
        'width':1280,'height':720,'source_identity':'a'*64,'pixel_checkpoint':True,
        'config_files':{},'config_lines':{},'environment':{},'resource_names':{}},recursive=True)
    options['modules']=module;options['graphics']=native;options['store']=store
    options['now']=lambda:clock['ms'];options['set_clock']=lambda value:clock.update(ms=value)
    options['cp932']=lambda text:text.encode('cp932');options['audio']=lambda *args:True
    system=module('runtime/majiro_syscalls.lua')['new'](options)
    vm=lua.eval("""function(mod,ops,system)
      local script={name='large-scene.mjo',main=0,source_sha256=string.rep('b',64),
        functions={{101,0}},code={{0,0x800,41},{6,0x82b}}}
      local vm=mod.new{opcodes=ops,loader=function()return script end,
        syscall=system.invoke,resume_action=system.resume_action,string_ops=system.strings}
      vm:begin(script.name);return vm
    end""")(module('runtime/majiro_vm.lua'),module('resources/scripts/opcodes.lua'),system)
    def call(name,*args):return system['providers'][name](vm,lua.table_from(args))
    return lua,system,vm,call


def run():
    folder=archive_dir('pixel_checkpoint_stream')
    rng=random.Random(20261207);w,h=1280,720
    raw=rng.randbytes(w*h*4)
    image=folder/'scene.png';Image.frombytes('RGBA',(w,h),raw).save(image)
    rgba=folder/'scene.rgba'
    palette=bytes(c for i in range(256)for c in (i,i,i))
    rgba.write_bytes(struct.pack('<III',w,h,32)+palette+raw)
    native=Pixels(initialize_font=False);portable=Portable(folder)
    try:
        for i in range(1,5):
            assert native(f'load {i} 1 {image}')=='OK'
            assert portable(f'load {i} 1 fixture://{rgba}')[0]=='OK'
        legacy=native('checkpoint_export')
        assert legacy=='ERR checkpoint pixels exceed portable save bound',legacy[:100]
        commands,maximum,total=stream(native)
        other,max_portable,total_portable=stream(lambda request:portable(request)[0])
        assert other==commands,(next((i,a[:150],b[:150])for i,(a,b)in enumerate(zip(commands,other))if a!=b),total,total_portable)
        assert total==total_portable and total>16*1024*1024
        for bad in ('checkpoint_export -1 0','checkpoint_export 0 1','checkpoint_export 99 0',
                    'checkpoint_export 1 1','checkpoint_export 1 99999999','checkpoint_export 1',
                    'checkpoint_export 1 0 extra'):
            assert native(bad).startswith('ERR'),bad
            try:portable(bad)
            except ValueError:pass
            else:raise AssertionError(bad)
        rows=[]
        for kind in ('lua51','luajit21'):
            native('reset');files={}
            lua,system,vm,call=fixture(kind,native,files)
            pages=[]
            for _ in range(4):
                page=call('$page_create',w,h);pages.append(page)
                assert native(f'release {page}')=='OK'
                assert native(f'load {page} 1 {image}')=='OK'
            vm['globals'][1][123]=456
            call('$save_point');assert call('$do_save',1)==0
            # Start a new runtime and provider, using only persisted chunks.
            native=Pixels(initialize_font=False)
            fresh,loaded,vm2,load=fixture(kind,native,files)
            load('$do_load',1)
            assert vm2['globals'][1][123]==456
            actual,max_load,total_load=stream(native)
            assert actual==commands
            vm2['run'](vm2,10);assert vm2['status']=='finished'
            rows.append({'runtime':kind,'cold_load_and_continue':True,'pages':len(pages),
                         'stored_chunks':len(files),'largest_reply':max_load,'scene_bytes':total_load})
        # Empty scenes terminate, and the old one-shot format still works.
        native('reset');assert stream(native)[0]==[]
        native('create 1 1 1 0');assert native('checkpoint_export').startswith('OK\n')
        report={'status':'passed','timestamp':timestamp(),'device_accessed':False,
            'scope':'production desktop and generated Android pixels; codec/store cold slots in Lua 5.1 and LuaJIT',
            'legacy_failure_reproduced':True,'scene_bytes':total,'commands':len(commands),
            'maximum_transport_reply':max(maximum,max_portable),'cases':rows,'evidence':str(folder)}
        write_json(folder/'report.json',report);write_json(ROOT/'reports/pixel_checkpoint_stream.json',report)
        print(json.dumps(report));return report
    finally:portable.close()


if __name__=='__main__':run()
