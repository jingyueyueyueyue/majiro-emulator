"""Large native/Android scenes, bounded export and real cold slot round trips."""
from importlib import import_module
from pathlib import Path
from statistics import median
from time import perf_counter_ns
import hashlib
import json
import random
import struct
import sys

from PIL import Image
from native_pixels import Pixels
from player_paths import player_path
from test_host_load_atomicity import captured_options
from test_screen_semantics import Portable

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'convert'))
from port_common import ROOT,archive_dir,timestamp,write_json


def stream(native,operation='checkpoint_export'):
    result=[];page=pixel=0;maximum=total=0
    while True:
        reply=native(f'{operation} {page} {pixel}')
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


def fixture(kind,native,files,asset=None,runtime=None,deferred=False):
    lua=import_module('lupa.'+kind).LuaRuntime(unpack_returned_tuples=True)
    clock={'ms':0}
    def module(name):
        path=Path(runtime)/Path(name).name if runtime and name.startswith('runtime/')else player_path(name)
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
    policy=lua.table_from({'progress_codec':module('runtime/majiro_progress.lua')}) if asset else None
    store=module('runtime/majiro_store.lua')['new'](codec,host,'a'*64,lua.table(),policy)
    options=lua.table_from({'names':module('resources/scripts/syscall_names.lua'),
        'width':1280,'height':720,'source_identity':'a'*64,'pixel_checkpoint':True,
        'deferred_save_pixels':deferred,
        'config_files':{},'config_lines':{},'environment':{},'resource_names':{}},recursive=True)
    options['modules']=module;options['graphics']=native;options['store']=store
    options['now']=lambda:clock['ms'];options['set_clock']=lambda value:clock.update(ms=value)
    options['cp932']=lambda text:text.encode('cp932');options['audio']=lambda *args:True
    if asset:
        options['asset']=lambda name,alpha:lua.table_from(asset,recursive=True)if name==asset['name']else None
    system=module('runtime/majiro_syscalls.lua')['new'](options)
    vm=lua.eval("""function(mod,ops,system)
      local script={name='large-scene.mjo',main=0,source_sha256=string.rep('b',64),
        functions={{101,0}},code={{0,0x800,41},{6,0x82b}}}
      local vm=mod.new{opcodes=ops,loader=function()return script end,
        syscall=system.invoke,resume_action=system.resume_action,string_ops=system.strings}
      vm:begin(script.name);return vm
    end""")(module('runtime/majiro_vm.lua'),module('resources/scripts/opcodes.lua'),system)
    def call(name,*args):return system['providers'][name](vm,lua.table_from(args))
    return lua,system,vm,call,store


def stored_commands(store,record):
    commands=[]
    for obj in record['graphics'].values():
        data=store['get'](store,obj)
        if data.startswith('MJS1\n'):data=store['codec']['decode'](data)
        assert data.startswith('batch\n');at=6
        while at<len(data):
            end=data.index('\n',at);size=int(data[at:end]);at=end+1
            commands.append(data[at:at+size]);at+=size
    return commands


def check_page_lifetime(graphics):
    def commands(*requests):
        for request in requests:
            assert graphics(request)=='OK',request

    def captured():
        return stream(graphics,'checkpoint_export_saved')[0]

    commands('reset','create 1 65 65 0','alpha 1 2 1','set 2 0 0 120',
             'drawmode 1 3','release 2','checkpoint_capture')
    original=stream(graphics)[0]
    assert captured()==original and graphics('checkpoint_compare_saved')=='OK 1'
    commands('drawmode 1 0','set 2 0 0 22')
    assert graphics('checkpoint_compare_saved')=='OK 0'
    commands('release 1','create 1 9 9 1','checkpoint_begin','checkpoint_capture')
    replacement=stream(graphics)[0]
    assert replacement==captured() and replacement!=original
    commands('checkpoint_rollback')
    assert stream(graphics)[0]==replacement and captured()==original
    commands('checkpoint_begin','checkpoint_capture','checkpoint_commit')
    assert captured()==replacement and graphics('checkpoint_compare_saved')=='OK 1'
    commands('checkpoint_begin','reset_pages','checkpoint_drop_saved')
    assert captured()==[]
    commands('checkpoint_rollback','checkpoint_begin','checkpoint_commit')
    assert captured()==replacement and stream(graphics)[0]==replacement
    commands('checkpoint_drop_saved')
    assert captured()==[] and stream(graphics)[0]==replacement
    commands('checkpoint_capture','reset')
    assert captured()==[] and stream(graphics)[0]==[]


def check_chapter_pages(kind,native,asset):
    # Repeated $exec discards the local holding each chapter selector's sheet.
    files={}
    name='sub_ruri_akarui_off.rct'
    asset=dict(asset,name=name)
    native('reset')
    lua,system,vm,call,_=fixture(kind,native,files,asset)
    state=system['state'];state['next_page']=1001
    dest=call('$page_create',64,64)
    for _ in range(40):
        old=call('$page_create_file_withalfa',name)
        vm['frames'][1]['locals'][6]=old
        call('$exec','large-scene.mjo')
        assert state['pages'][old] is None and native('stats')=='OK 1 16384'
    # Preserve the sheet if either handle is still accessible.
    live=call('$page_create_file_withalfa',name)
    mask=call('$get_alfapage',live)
    call('$exec','large-scene.mjo',live)
    assert state['pages'][live] is not None
    vm['globals'][1][45]=lua.table_from([mask])
    call('$exec','large-scene.mjo')
    assert native('stats')=='OK 3 49152'
    # Simulate a legacy slot with unreachable sheets and a referenced mask.
    for _ in range(5):call('$page_create_file_withalfa',name)
    call('$save_point');assert call('$do_save',1)==0
    native('reset')
    _,loaded,restored,load,_=fixture(kind,native,files,asset)
    load('$do_load',1)
    assert native('stats')=='OK 3 49152' and load('$get_alfapage',live)==mask
    assert load('$do_save',2)==0
    load('$do_load',2)
    assert native('stats')=='OK 3 49152'
    restored['globals'][1][45]=None
    load('$exec','large-scene.mjo')
    assert native('stats')=='OK 1 16384'
    # The temporary RGBA source must blend exactly like the separate mask.
    load('$pic_unpack',dest,name)
    actual=stream(native)[0]
    assert native('stats')=='OK 1 16384'
    assert native('reset')=='OK'
    assert native(f'create {dest} 64 64 0 32')=='OK'
    page=load('$page_create_file_withalfa',name)
    load('$grp_extcopy',page,0,0,64,64,dest,0,0,0)
    load('$page_release',page)
    assert stream(native)[0]==actual
    native('reset')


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
        check_page_lifetime(native)
        check_page_lifetime(lambda request:portable(request)[0])
        rows=[]
        for kind in ('lua51','luajit21'):
            native('reset');files={}
            trace=[]
            def tracked(request):
                trace.append(request.split(' ',1)[0]);return native(request)
            lua,system,vm,call,store=fixture(kind,tracked,files,deferred=True)
            pages=[]
            for _ in range(4):
                page=call('$page_create',w,h);pages.append(page)
                assert native(f'release {page}')=='OK'
                assert native(f'load {page} 1 {image}')=='OK'
            vm['globals'][1][123]=456
            trace.clear()
            call('$save_point')
            assert trace==['checkpoint_capture'] and files=={}
            # Simulate the menu reusing a handle after the story save point.
            assert native(f'release {pages[0]}')=='OK'
            assert native(f'create {pages[0]} 2 2 0')=='OK'
            assert call('$do_save',1)==0
            assert 'checkpoint_compare_saved' in trace and 'checkpoint_export_saved' in trace
            # Start a new runtime and provider, using only persisted chunks.
            native=Pixels(initialize_font=False)
            fresh,loaded,vm2,load,loaded_store=fixture(kind,native,files,deferred=True)
            load('$do_load',1)
            assert vm2['globals'][1][123]==456
            actual,max_load,total_load=stream(native)
            assert actual==commands
            vm2['run'](vm2,10);assert vm2['status']=='finished'
            rows.append({'runtime':kind,'cold_load_and_continue':True,'pages':len(pages),
                         'stored_chunks':len(files),'largest_reply':max_load,'scene_bytes':total_load})
        resource_image=folder/'resource.png'
        Image.frombytes('RGBA',(64,64),rng.randbytes(64*64*4)).save(resource_image)
        asset={'name':'scene','file':str(resource_image),'width':64,'height':64,'source_depth':32}
        for kind in ('lua51','luajit21'):
            check_chapter_pages(kind,native,asset)
        def resource_roundtrip(kind,migrate=False,mutate=False,single_replay=True,after_capture=False,deferred=False):
            native=Pixels(initialize_font=False);files={}
            lua,system,vm,call,store=fixture(kind,native,files,asset,deferred=deferred)
            page=call('$page_create_file','scene')
            if mutate:assert native(f'set {page} 0 0 16711680')=='OK'
            call('$save_point')
            expected=stream(native)[0]
            if after_capture:call('$grp_boxfill',page,0,0,64,64,16711680)
            live=stream(native)[0]
            if after_capture:assert live!=expected
            options=captured_options(lua,system['providers']['$do_save'])
            options['save_recipe_single_replay']=single_replay
            graphics=options['graphics'];digest=store['digest']
            resets=fingerprints=exports=0
            def counted_graphics(request):
                nonlocal resets,exports
                if request=='reset_pages':resets+=1
                if request.startswith('checkpoint_export'):exports+=1
                return graphics(request)
            def counted_digest(data):
                nonlocal fingerprints
                fingerprints+=1
                return digest(data)
            options['graphics']=counted_graphics;store['digest']=counted_digest
            def unnecessary_thumbnail_hash(*args):
                raise AssertionError('hashed a thumbnail key for a slot without a thumbnail')
            store['object_key']=unnecessary_thumbnail_hash
            assert call('$do_save',1)==0
            assert stream(native)[0]==live,'verification did not restore the live graphics'
            assert resets==(1 if single_replay else 2)
            assert fingerprints==(0 if single_replay else 2)
            if deferred:assert bool(exports)==mutate
            verification={'replays':resets,'sha256_calls':fingerprints,'exports':exports}
            if after_capture:
                call('$grp_boxfill',page,0,0,64,64,255)
                assert call('$do_save',2)==0
                assert resets==verification['replays'],'verified point was replayed a second time'
            record=system['state']['save_catalog']['slot_00001']
            assert record['storage_format']==4
            commands=stored_commands(store,record)
            if after_capture:
                assert commands==stored_commands(store,system['state']['save_catalog']['slot_00002'])
            if mutate:
                assert any(value.startswith('page_pixels ')for value in commands)
                assert system['state']['save_recipe_stats']['fallback']==1
            else:
                assert any(value.startswith(('load ','load8 ','page_meta '))for value in commands),(commands,dict(system['state']['save_recipe_stats'].items())if system['state']['save_recipe_stats']else None)
                assert not any(value.startswith(('page_pixels ','page_state '))for value in commands)
            if migrate:
                legacy=lua.table()
                for i,command in enumerate(expected,1):
                    batch='batch\n'+str(len(command.encode()))+'\n'+command
                    legacy[i]=store['put'](store,store['codec']['encode'](batch))
                packet=store['codec']['decode'](store['get'](store,record['snapshot']))
                progress=lua.execute(player_path('runtime/majiro_progress.lua').read_text('utf8'))
                packet['state']['progress']=progress['unpack'](packet['state']['progress'])
                packet['progress_format']=None
                packet['state']['missing_picture_queries']=lua.table_from({'obsolete':'cache'})
                record['snapshot']=store['put'](store,store['codec']['encode'](packet))
                record['graphics']=legacy;record['storage_format']=2
                for _ in range(10000):
                    if system['saves']['stats']()['upgrade_done']:break
                    system['saves']['maintenance_step']()
                else:raise AssertionError('save migration exceeded its step budget')
                record=system['state']['save_catalog']['slot_00001']
                commands=stored_commands(store,record)
                assert record['storage_format']==4
                assert not any(value.startswith(('page_pixels ','page_state '))for value in commands)
                packet=store['codec']['decode'](store['get'](store,record['snapshot']))
                assert packet['progress_format']==1 and packet['state']['missing_picture_queries']is None
                assert system['saves']['stats']()['upgraded_slots']==1
                if deferred:
                    assert fingerprints==0, 'native migration hashed exported pixels'
                    assert stream(native, 'checkpoint_export_saved')[0]==expected
            native=Pixels(initialize_font=False)
            fresh,loaded,vm2,load,loaded_store=fixture(kind,native,files,asset)
            load('$do_load',1)
            actual=stream(native)[0]
            assert actual==expected
            return {'runtime':kind,'legacy_migrated':migrate,'dynamic_pixel_fallback':mutate,
                    'journal_mutated_after_capture':after_capture,'verification':verification,
                    'deferred_pixels':deferred,
                    'cold_pixel_match':True,'stored_files':len(files),
                    'stored_bytes':sum(len(value.encode())for value in files.values()),
                    'graphics_commands':len(commands)}
        resource_rows=[resource_roundtrip(kind)for kind in('lua51','luajit21')]
        resource_rows.append(resource_roundtrip('lua51',migrate=True))
        resource_rows.append(resource_roundtrip('luajit21',migrate=True,deferred=True))
        resource_rows.append(resource_roundtrip('luajit21',mutate=True))
        resource_rows.append(resource_roundtrip('luajit21',after_capture=True))
        resource_rows.append(resource_roundtrip('luajit21',single_replay=False))
        resource_rows.extend(resource_roundtrip(kind,after_capture=True,deferred=True)
                             for kind in ('lua51','luajit21'))
        resource_rows.append(resource_roundtrip('luajit21',mutate=True,deferred=True))
        # Alternate the same native scene between the eager and deferred Lua
        # paths. Each point changes one page, and only capture time is measured.
        native('reset')
        for i in range(1,5):assert native(f'load {i} 1 {image}')=='OK'
        trace=[]
        def counted(request):
            op=request.split(' ',1)[0]
            reply=native(request)
            trace.append((op,len(reply)))
            return reply
        fixtures={mode:fixture('luajit21',counted,{},deferred=mode) for mode in (False,True)}
        samples={False:[],True:[]};transport={}
        for i in range(14):
            mode=i%2==1
            if mode:assert native(f'set 1 0 0 {i}')=='OK'
            lua,_,_,call,_=fixtures[mode]
            lua.eval('collectgarbage')('collect')
            trace.clear()
            began=perf_counter_ns()
            call('$save_point')
            elapsed=(perf_counter_ns()-began)/1e6
            if i>=2:samples[mode].append(elapsed)
            transport[mode]=sum(size for op,size in trace if op.startswith('checkpoint_export'))
        assert transport[False]>16*1024*1024 and transport[True]==0
        capture_comparison={name:{'median_ms':median(samples[mode]),'samples_ms':samples[mode],
                                  'export_bytes_per_point':transport[mode]}
                            for mode,name in ((False,'eager'),(True,'deferred'))}
        # Empty scenes terminate, and the old one-shot format still works.
        native('reset');assert stream(native)[0]==[]
        native('create 1 1 1 0');assert native('checkpoint_export').startswith('OK\n')
        report={'status':'passed','timestamp':timestamp(),'device_accessed':False,
            'scope':'production desktop and generated Android pixels; codec/store cold slots in Lua 5.1 and LuaJIT',
            'legacy_failure_reproduced':True,'scene_bytes':total,'commands':len(commands),
            'maximum_transport_reply':max(maximum,max_portable),'cases':rows,
            'snapshot_lifecycle':['desktop','portable'],'capture_comparison':capture_comparison,
            'resource_reconstruction':resource_rows,'evidence':str(folder)}
        write_json(folder/'report.json',report);write_json(ROOT/'reports/pixel_checkpoint_stream.json',report)
        print(json.dumps(report));return report
    finally:portable.close()


if __name__=='__main__':run()
