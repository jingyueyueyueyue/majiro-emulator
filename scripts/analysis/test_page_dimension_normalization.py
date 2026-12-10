"""Compare signed page sizes against SUMIRE's original allocation wrappers."""
from pathlib import Path
from importlib import import_module
import argparse
import json
import sys

ROOT=Path(__file__).resolve().parents[2]
WORKSPACE=next(p for p in ROOT.parents if (p/'unified-launcher').is_dir())
sys.path.insert(0,str(ROOT/'scripts/convert'))
from port_common import archive_dir,sha256,write_json,timestamp
from test_new_graphics_abi import FunctionFixture
from native_pixels import Pixels

EXE_SHA256='66206d7d9700d812b10ca60be5d2eb1f9f8f9e69d41afd89b2e3fa19b627018b'
SIZES=((0,0),(0,38),(619,0),(-1,29),(64,-1),(-9,-7),(-2147483648,2),(1,1),(619,38))


def original(exe,args,alpha):
    f=FunctionFixture({'path':str(exe),'exe_sha256':EXE_SHA256})
    allocations=[];diagnostics=[]
    f.hook(0x44e730,lambda sp:f.top)
    f.hook(0x440d60,lambda sp:diagnostics.append(f.read(sp+4)) or 0)
    f.hook(0x44e550,lambda sp:setattr(f,'result',f.read(sp+4)) or 0)
    def allocate(sp,depth):
        address=0x10040000+len(allocations)*0x1000
        allocations.append({'width':f.read(sp+4),'height':f.read(sp+8),'depth':depth})
        return address
    f.hook(0x4746b0,lambda sp:allocate(sp,32))
    f.hook(0x4748b0,lambda sp:allocate(sp,8))
    f.call(0x44adf0 if alpha else 0x44aba0,args)
    assert f.result==0x10040000
    assert len(diagnostics)==int(args[0]<=0 or args[1]<=0)
    return allocations


def runtime(flavor,runtime_path):
    lua=import_module('lupa.'+flavor).LuaRuntime(unpack_returned_tuples=True)
    def module(name):
        path=runtime_path/Path(name).name
        if not path.is_file():path=ROOT/'player/tables'/Path(name).name
        return lua.execute(path.read_text('utf8'))
    pixels=Pixels(initialize_font=False)
    options=lua.table_from({'names':module('syscall_names.lua'),'width':1024,'height':576,
                           'modules':module,'now':lambda:0})
    for name in ('config_files','config_lines','environment','resource_names','image_metadata','movies'):
        options[name]=lua.table()
    def graphics(request):
        reply=pixels(request)
        assert reply.startswith('OK'),(request,reply)
        return reply
    options['graphics']=graphics
    system=module('majiro_syscalls.lua')['new'](options)
    vm=lua.table()
    def fail(self,why):raise ValueError(why)
    vm['fail']=fail
    vm['frame']=lambda self:None
    return lua,system,vm,pixels


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--runtime',type=Path,default=ROOT/'player/runtime')
    p.add_argument('--output',type=Path,default=ROOT/'reports/page_dimension_normalization.json')
    args=p.parse_args()
    folder=archive_dir('page_dimension_normalization')
    exe=next(p for p in (WORKSPACE/'games/MajiroGames/SUMIRE').glob('*.exe')if sha256(p)==EXE_SHA256)
    rows=[]
    for flavor in ('lua51','luajit21'):
        lua,system,vm,pixels=runtime(flavor,args.runtime)
        for alpha in (False,True):
            for size in SIZES:
                expected=original(exe,list(size),alpha)
                name='$page_create_withalfa' if alpha else '$page_create'
                page=system['providers'][name](vm,lua.table_from(size))
                state=system['state']['pages'];ids=[page]+([state[page]['antidata']]if alpha else [])
                actual=[{key:state[i][key]for key in ('width','height','depth')}for i in ids]
                assert actual==expected,(flavor,size,alpha,actual,expected)
                assert pixels(f'fill {page} 0 0 1 1 65280')=='OK'
                assert pixels(f'get {page} 0 0')=='OK 65280'
                rows.append({'runtime':flavor,'size':size,'alpha':alpha,'allocations':actual,'matches_original':True})
        for size in ((0,0),(-1,29),(619,38)):
            expected=original(exe,[*size,0],False)
            page=system['providers']['$page_create'](vm,lua.table_from([*size,0]))
            actual=[{key:system['state']['pages'][page][key]for key in ('width','height','depth')}]
            assert actual==expected
            rows.append({'runtime':flavor,'size':size,'indexed':True,'matches_original':True})
        for size in ((1.5,2),(32769,1),(1,32769),(float('inf'),1),(-2147483649,1),(32768,32768)):
            before=system['state']['next_page']
            try:system['providers']['$page_create'](vm,lua.table_from(size))
            except ValueError as error:
                assert str(error)in ('invalid page dimensions','page allocation budget exceeded')
            else:raise AssertionError(('invalid allocation accepted',size))
            assert system['state']['next_page']==before
    report={'status':'passed','timestamp':timestamp(),'original_exe_sha256':EXE_SHA256,
            'cases':rows,'original_comparisons':len(rows),'invalid_inputs_rejected_per_runtime':6,
            'device_accessed':False,'player_saves_used':False,'evidence':str(folder),
            'scope':'Real x86 signed page allocation wrappers, dual Lua providers and native pixel allocation; allocation limits retained.'}
    write_json(folder/'report.json',report);write_json(args.output,report)
    print(json.dumps({'status':'passed','original_comparisons':len(rows),'lua_runtimes':2}))


if __name__=='__main__':main()
