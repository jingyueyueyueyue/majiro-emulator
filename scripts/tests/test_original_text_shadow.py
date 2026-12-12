"""Recover text effect modes from original x86 and verify portable compositing."""
from pathlib import Path
import json
import os
import struct
import subprocess
import sys

import unicorn
from unicorn import x86_const as reg
from original_text import TextOracle
sys.path[:0]=[str(Path(__file__).resolve().parents[1]/part)for part in("convert","build")]
from port_common import ROOT,archive_dir,read_json,sha256,timestamp,write_json
from build_player_core import msvc_environment
from generate_portable_pixels import generate


def original():
    sample=next(x for x in read_json(ROOT/"reports/opcode_dispatch.json")["samples"]
                if x["sample"]=="happy_princess")
    assert sample["exe_sha256"]=="371fc97d0500b2bb20d23a82e604630d52ec9eb994d7bf32aba34eeae08571f1"
    entries=next(x["entries"]for x in read_json(ROOT/"reports/syscall_dispatch.json")["samples"]
                 if x["sample"]==sample["sample"])
    fixture=TextOracle(sample,entries);machine=fixture.machine
    observed=[];calls=[]
    def hook(uc,address,size,data):
        stack=uc.reg_read(reg.UC_X86_REG_ESP)
        if address==0x445650:
            args=struct.unpack("<5I",uc.mem_read(stack+4,20))
            x,y,_,_=struct.unpack("<4i",uc.mem_read(args[3],16))
            calls.append([x-50,y-60,args[4]&0xffffff])
        fixture._return(0,0)
    for address in(0x440150,0x445650):
        machine.hook_add(unicorn.UC_HOOK_CODE,hook,begin=address,end=address)
    for height in(16,20,24,30,36):
        for mode in(0,1,2,3,4,127,128):
            stack=fixture.STACK+0x8000;page=fixture.DATA+0x70000;output=page+0x1000
            for address,size in((stack,0x1000),(page,0x1000),(output,32)):
                machine.mem_write(address,bytes(size))
            machine.reg_write(reg.UC_X86_REG_ESP,stack)
            machine.reg_write(reg.UC_X86_REG_EBX,fixture.font)
            machine.reg_write(reg.UC_X86_REG_EBP,max(1,height//18))
            machine.reg_write(reg.UC_X86_REG_EDX,height)
            for address,value in((fixture.font+0x28,height),
                (fixture.font+0x38,(mode<<24)|0x123456),
                (fixture.font+0x48,50),(fixture.font+0x4c,60),(0x4eeb34,page)):
                fixture.write_u32(address,value)
            for offset,value in((0x50,100),(0x54,height),(0xb8,page),(0xc0,output),
                                 (0x7c,max(1,height//9)),(0x38,0),(0x3c,0),(0x40,100)):
                fixture.write_u32(stack+offset,value)
            calls.clear();machine.emu_start(0x414301,0x415403,count=20000)
            assert machine.reg_read(reg.UC_X86_REG_EIP)==0x415403
            observed.append({"height":height,"mode":mode,"effects":list(calls)})
    return observed


def main():
    folder=archive_dir("original_text_shadow")
    rows=original()
    write_json(folder/"original.json",rows)
    generated=folder/"portable_pixels.cpp";generate(generated)
    source=folder/"shadow_checks.cpp"
    source.write_text(r'''
#include "text_shadow.hpp"
#include "portable_pixels.hpp"
#include <cassert>
#include <iostream>
#include <limits>
int main(){
    for(int h:{16,20,24,30,36})for(int mode:{0,1,2,3,4,127,128}){
        auto effects=majiro::text_shadow(h,(uint32_t(mode)<<24)|0x123456);
        std::cout<<h<<" "<<mode;
        for(const auto& value:effects)std::cout<<" "<<value.x<<","<<value.y<<","<<value.color;
        std::cout<<"\n";
    }
    assert(majiro::text_shadow(20,0xffffffffu).empty());
    using majiro::pixels::GlyphRaster;
    for(auto malformed:std::vector<std::vector<uint8_t>>{{},{1,2,3},{1,2,0,0,0,1,0,0,0},
            {1,255,255,255,255,255,255,255,255}}){
        try{GlyphRaster::unpack(std::move(malformed));assert(false);}
        catch(const std::runtime_error&){}
    }
    std::vector<uint8_t> large(257,193);
    large.insert(large.end(),{1,1,0,0,1,0,0,0});
    const auto* storage=large.data();
    auto retained=GlyphRaster::unpack(std::move(large));
    assert(retained.width==257&&retained.height==1&&retained.alpha.size()==257);
    assert(retained.alpha.data()==storage&&retained.alpha.back()==193);
    std::vector<uint8_t> frame;
    majiro::pixels::Host host;
    const GlyphRaster ink{5,4,{0,1,127,128,255, 254,85,173,0,1, 255,0,44,241,2, 7,139,0,253,255}};
    host.glyphs=[&](const auto&,int,const auto&,const auto& message,bool){
        if(message=="edges")return ink;
        std::vector<uint8_t> mask(400,0);mask[10*20+10]=255;
        mask.insert(mask.end(),{20,0,0,0,20,0,0,0});
        return GlyphRaster::unpack(std::move(mask));
    };
    majiro::Image background;
    background.width=9;background.height=7;background.rgba.resize(9*7*4);
    for(size_t at=0;at<background.rgba.size();++at)background.rgba[at]=uint8_t(at*37+13);
    host.load=[&](const std::string&,bool){return background;};
    host.png=[&](const std::string&,int,int,const auto& bytes){frame=bytes;};
    host.present=[&](int,int,std::vector<uint8_t> bytes){frame=std::move(bytes);};
    majiro::pixels::install(std::move(host));
    auto api=[](const std::string& text){
        auto reply=majiro::pixels::command(text);assert(reply.starts_with("OK"));
        return reply;
    };
    api("create 1 40 40 0");api("fill 1 0 0 40 40 16777215");
    api("glyphs 1 5 5 20 10 16777215 50331648\nfixture\n20\nA");
    api("present 1 screen");
    auto pixel=[&](int x,int y){return frame[(size_t(y)*40+x)*4];};
    assert(pixel(15,15)==255); // foreground
    assert(pixel(14,14)==0&&pixel(16,15)==0); // thin eight-neighbour stroke
    assert(pixel(17,17)==128&&pixel(17,16)==128); // mode 3 lightened drop
    assert(pixel(18,15)==255); // old radius=3 incorrectly painted this black
    // Independent scalar reference: visit every source sample and clip after
    // applying the effect, just as the original portable painter did.
    for(bool masked:{false,true}){
        auto verify=[&](const std::string& request,int x,int y,uint32_t shadow){
            api("reset");api("load 1 1 fixture");
            auto expected=background.rgba;
            std::vector<unsigned> reverse(9*7);
            if(masked){
                api("create 2 9 7 0 8");api("fill 2 0 0 3 7 255");api("fill 2 3 0 3 7 131");
                api("antidata 1 2");
                for(int i=0;i<63;++i)reverse[i]=i%9<3?255:i%9<6?131:0;
            }
            assert(api(request)=="OK 5 4");
            auto layers=majiro::text_shadow(20,shadow);
            layers.push_back({0,0,0x123456});
            for(auto effect:layers)for(int j=0;j<ink.height;++j)for(int i=0;i<ink.width;++i){
                int px=x+i+effect.x,py=y+j+effect.y;
                unsigned a=ink.alpha[j*ink.width+i];
                if(!a||px<0||py<0||px>=9||py>=7||px<x||py<y||px>=x+ink.width||py>=y+ink.height)continue;
                const int index=py*9+px;
                const unsigned prior=255-reverse[index],out=a+(prior*(255-a)+127)/255;
                auto* dest=expected.data()+4*index;
                for(int c=0;c<3;++c){
                    const unsigned src=(effect.color>>(8*c))&255;
                    dest[c]=uint8_t(masked?(src*a+(dest[c]*prior*(255-a)+127)/255+out/2)/out
                                           :(dest[c]*(255-a)+src*a+127)/255);
                }
                dest[3]=255;reverse[index]=255-out;
            }
            if(masked){
                api("antidata 1 0");
                for(int i=0;i<63;++i){
                    const auto value=std::to_string(reverse[i]);
                    assert(api("pixel 2 "+std::to_string(i%9)+" "+std::to_string(i/9))==
                           "OK "+value+" "+value+" "+value+" 255");
                }
            }
            api("png 1 raw");assert(frame==expected);
        };
        for(unsigned mode:{0u,1u,2u,3u,4u,128u}){
            const uint32_t shadow=(mode<<24)|0x234765;
            auto glyphs=[&](int64_t x,int64_t y){
                return "glyphs 1 "+std::to_string(x)+" "+std::to_string(y)+" 20 10 1193046 "+
                    std::to_string(shadow)+"\nfixture\n5\nedges";
            };
            verify(glyphs(2,1),2,1,shadow);
            verify(glyphs(-2,-1),-2,-1,shadow);
            verify(glyphs(7,5),7,5,shadow);
            verify(glyphs(std::numeric_limits<int64_t>::min(),0),-20,0,shadow);
            verify(glyphs(0,std::numeric_limits<int64_t>::max()),0,20,shadow);
        }
        verify("text 1 -1 1 20 0 1193046 9 6 0\nfixture\nedges",1,2,0xffffffffu);
        verify("text 1 1 2 20 0 1193046 3 1 -2\nfixture\nedges",-1,1,0xffffffffu);
        verify("text 1 9223372036854775807 0 20 0 1193046 9 0 -2\nfixture\nedges",20,0,0xffffffffu);
        verify("text 1 0 -9223372036854775808 20 0 1193046 0 1 0\nfixture\nedges",0,-20,0xffffffffu);
    }
    std::cout<<"PIXELS passed\n";
}
''',encoding="utf8")
    env=msvc_environment()
    compiler=Path(env["VCTOOLSINSTALLDIR"])/"bin/Hostx64/x64/cl.exe"
    binary=folder/"shadow_checks.exe"
    command=[str(compiler),"/nologo","/O2","/EHsc","/std:c++20","/utf-8",
             "/I"+str(ROOT/"player/core"),str(source),str(generated),
             "/Fo"+str(folder)+os.sep,"/Fe"+str(binary)]
    result=subprocess.run(command,cwd=folder,env=env,capture_output=True,timeout=60)
    (folder/"compile.txt").write_bytes(result.stdout+result.stderr)
    assert result.returncode==0,str(folder/"compile.txt")
    result=subprocess.run([str(binary)],capture_output=True,timeout=30)
    (folder/"run.txt").write_bytes(result.stdout+result.stderr)
    assert result.returncode==0,str(folder/"run.txt")
    lines=result.stdout.decode().splitlines();assert lines.pop()=="PIXELS passed"
    assert len(lines)==len(rows)
    for text,expected in zip(lines,rows):
        height,mode,*effects=text.split()
        assert int(height)==expected["height"]and int(mode)==expected["mode"]
        assert [list(map(int,e.split(",")))for e in effects]==expected["effects"],expected
    report={"status":"passed","timestamp":timestamp(),"original_cases":len(rows),
            "portable_pixel_checks":6,"mask_transport_checks":6,"raster_comparison_cases":68,
            "original_code_range":["0x414301","0x415403"],
            "scope":"original effect dispatch and exact ordered color/offset samples; real shared pixel composition",
            "device_accessed":False,"evidence":str(folder.relative_to(ROOT)),
            "source_sha256":{name:sha256(ROOT/name)for name in(
                "player/core/text_shadow.hpp","player/core/portable_pixels.hpp","player/core/portable_pixels_wrapper.inc")}}
    write_json(folder/"report.json",report);write_json(ROOT/"reports/original_text_shadow_tests.json",report)
    print(json.dumps(report))
    return 0


if __name__=="__main__":raise SystemExit(main())
