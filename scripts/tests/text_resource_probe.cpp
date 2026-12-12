// Compiles the exact Android loader functions (generated text_loader.inc).
// Only JNI/filesystem transport is replaced. No game executable is opened.
#include "../../player/core/lua_script.hpp"
#include "../../player/core/majiro_core.hpp"
#include "../../player/core/image_resource.hpp"
#include "../../player/core/text_resource.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
namespace fs=std::filesystem;
lua_State* lua;
fs::path root,project;
std::string translation_mode;
struct PatchLayer{std::string directory,kind,encoding;};
std::vector<PatchLayer> patch_layers;
struct Source{int descriptor;std::string name,scope;std::map<std::string,std::string> packaged_text_digests;uint64_t base_offset=0;};
struct Entry{size_t archive;majiro::Member member;std::string name;};
std::vector<Source> sources;
std::vector<fs::path> descriptors;
std::map<std::string,Entry> members;
std::set<std::string> names;
std::set<std::string> loose_names;
std::map<std::string,std::string> text_snapshot;
std::map<std::string,std::set<std::string>> text_catalog;
bool text_snapshot_ready=false;
majiro::TextSnapshotCache text_bytes;
size_t file_bytes=0,arc_bytes=0,hash_bytes=0,file_reads=0,arc_reads=0,hash_calls=0;
int parsed_scripts=0;
void need(bool value,const std::string& why){if(!value)throw std::runtime_error(why);}
std::string utf8(const fs::path& p){auto s=p.u8string();return {s.begin(),s.end()};}
std::vector<uint8_t> read_at(int fd,uint64_t offset,size_t size){
    need(size<=64*1024*1024,"fixture resource size");
    std::ifstream file(descriptors.at(fd),std::ios::binary);need(bool(file),"fixture open");
    file.seekg(offset);std::vector<uint8_t> bytes(size);file.read(reinterpret_cast<char*>(bytes.data()),size);
    need(size_t(file.gcount())==size,"fixture short read");arc_bytes+=size;++arc_reads;return bytes;
}
std::vector<uint8_t> java_read(const std::string& path,bool asset=false,bool* found=nullptr){
    auto file=(asset?project/"player":root)/fs::u8path(path);
    bool exists=fs::is_regular_file(file);if(found)*found=exists;
    if(!exists)return {};
    std::ifstream input(file,std::ios::binary);need(bool(input),"fixture open");
    auto size=fs::file_size(file);need(size<=64*1024*1024,"fixture size");
    std::vector<uint8_t> raw(size);input.read(reinterpret_cast<char*>(raw.data()),size);
    need(size_t(input.gcount())==size,"fixture read");
    if(!asset){file_bytes+=size;++file_reads;}
    return raw;
}
template<class Bytes> std::string hash(const Bytes& data){
    hash_bytes+=data.size();++hash_calls;
    BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE digest=nullptr;
    need(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"SHA provider");
    need(BCryptCreateHash(algorithm,&digest,nullptr,0,nullptr,0,0)>=0,"SHA creation");
    uint8_t bytes[32]{};
    auto status=BCryptHashData(digest,const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(data.data())),ULONG(data.size()),0);
    if(status>=0)status=BCryptFinishHash(digest,bytes,sizeof(bytes),0);
    BCryptDestroyHash(digest);BCryptCloseAlgorithmProvider(algorithm,0);need(status>=0,"SHA digest");
    std::ostringstream out;out<<std::hex<<std::setfill('0');
    for(auto byte:bytes)out<<std::setw(2)<<unsigned(byte);return out.str();
}
std::string convert(const std::vector<uint8_t>& bytes,const char* from,const char* to){
    auto page=[](const std::string& value)->UINT{
        if(value=="windows-31j")return 932;if(value=="GBK")return 936;if(value=="UTF-8")return CP_UTF8;
        throw std::runtime_error("unknown fixture charset");
    };
    if(bytes.empty())return {};
    UINT source=page(from),target=page(to);
    int count=MultiByteToWideChar(source,MB_ERR_INVALID_CHARS,reinterpret_cast<const char*>(bytes.data()),int(bytes.size()),nullptr,0);
    need(count>0,"invalid declared source encoding");
    std::wstring wide(count,0);
    need(MultiByteToWideChar(source,MB_ERR_INVALID_CHARS,reinterpret_cast<const char*>(bytes.data()),int(bytes.size()),wide.data(),count)==count,
        "fixture wide conversion");
    BOOL used=FALSE;BOOL* usedp=target==CP_UTF8?nullptr:&used;
    DWORD flags=target==CP_UTF8?WC_ERR_INVALID_CHARS:WC_NO_BEST_FIT_CHARS;
    count=WideCharToMultiByte(target,flags,wide.data(),int(wide.size()),nullptr,0,nullptr,usedp);
    need(count>0&&!used,"unmappable fixture text");
    std::string result(count,0);
    need(WideCharToMultiByte(target,flags,wide.data(),int(wide.size()),result.data(),count,nullptr,usedp)==count&&!used,
        "unmappable fixture text");return result;
}
// The production storage callback is extracted below. Simulate only JNI,
// including the trailing representation flag supplied by SaveChunkIO.
using jstring=std::string*;
using jbyteArray=std::string*;
using jbyte=signed char;
struct TextTransport {
    std::map<std::string,std::string> chunks;
    std::string input,payload,reply;
    std::string* CallStaticObjectMethod(void*,std::string_view operation,jstring name){
        if(operation=="storage"){
            need(*name=="save_read index.mjs"||name->starts_with("pc_"),"unexpected text storage request");
            reply="OK text";return &reply;
        }
        need(operation=="readSaveChunk","unexpected chunk read");
        auto found=chunks.find(*name);
        return found==chunks.end()?nullptr:&found->second;
    }
    void CallStaticVoidMethod(void*,std::string_view operation,jstring name,jbyteArray data){
        need(operation=="writeSaveChunk"&&name->ends_with(".mjb"),"unexpected chunk write");
        chunks[*name]=*data+char(0);
    }
    int GetArrayLength(jbyteArray data){return int(data->size());}
    void GetByteArrayRegion(jbyteArray data,int at,int count,jbyte* output){
        need(at==0&&size_t(count)==data->size(),"incomplete chunk transport");
        std::memcpy(output,data->data(),count);
    }
    void DeleteLocalRef(void*){}
} text_transport;
TextTransport* env=&text_transport;
void* bridge=nullptr;
jstring java_string(const std::string& input){env->input=input;return &env->input;}
jbyteArray byte_array(std::string_view bytes){env->payload=bytes;return &env->payload;}
std::string_view method(std::string_view name,std::string_view signature){
    need((name=="readSaveChunk"&&signature=="(Ljava/lang/String;)[B")||
         (name=="writeSaveChunk"&&signature=="(Ljava/lang/String;[B)V")||
         (name=="storage"&&signature=="(Ljava/lang/String;)Ljava/lang/String;"),"storage method signature");
    return name;
}
void checked_java(){}
std::string native_string(jstring value){return *value;}
namespace jni_probe {
using jobject=void*;using jclass=void*;using jthrowable=void*;using jstring=void*;
using jint=int;using jintArray=std::vector<int>*;
struct Java {
    bool pending=false;
    int fault=0,refs=0,strings=0;
    std::vector<int> array;
    bool ExceptionCheck(){return pending;}
    void ExceptionClear(){pending=false;}
    void* local(int point){
        if(point==fault){pending=true;return nullptr;}
        ++refs;return this;
    }
    void* ExceptionOccurred(){return local(1);}
    void* FindClass(const char*){return local(2);}
    void* GetMethodID(void* cls,const char*,const char*){
        need(cls&&!pending,"invalid class lookup");pending=fault==3;return pending?nullptr:this;
    }
    void* CallObjectMethod(void* obj,void* method){
        need(obj&&method&&!pending,"invalid Throwable.toString");return local(4);
    }
    const char* GetStringUTFChars(void* message,void*){
        need(message&&!pending,"invalid message");if(fault==5){pending=true;return nullptr;}
        ++strings;return "original throwable";
    }
    void ReleaseStringUTFChars(void*,const char*){--strings;}
    void DeleteLocalRef(void* obj){if(obj)--refs;}
    void* NewGlobalRef(void*){pending=fault==6;return pending?nullptr:this;}
    jintArray NewIntArray(size_t n){
        if(fault==7){pending=true;return nullptr;}
        ++refs;array.resize(n);return &array;
    }
    void SetIntArrayRegion(jintArray a,int,size_t n,const int* data){
        need(a&&!pending,"invalid int array");pending=fault==8;std::copy_n(data,n,a->data());
    }
    int GetArrayLength(jintArray a){need(a&&!pending,"invalid bitmap");return int(a->size());}
    void GetIntArrayRegion(jintArray a,int,int n,int* data){
        std::copy_n(a->data(),n,data);pending=fault==9;
    }
} java;
Java* env=&java;
void* throwable_to_string=nullptr;
}
#include "text_loader.inc"
namespace jni_probe {
void verify(){
    for(int fault=0;fault<=9;++fault){
        java.fault=fault;
        throwable_to_string=fault==0?&java:nullptr;
        bool caught=false;
        try{
            if(fault<=5){java.pending=true;checked_java();}
            else if(fault==6)global_reference(java.local(0));
            else bitmap_values(int_array({1,1,123}));
        }catch(const std::runtime_error& error){
            caught=true;
            need(std::string(error.what())==(fault>=1&&fault<=5?"Java host error":"original throwable"),
                 "secondary JNI failure lost its fallback");
        }
        need(caught&&!java.pending&&!java.refs&&!java.strings,"JNI failure leaked a reference or exception");
    }
    java.fault=0;
    for(auto values:std::vector<std::vector<int>>{{},{1,1},{-1,1,0},{2,2,0}}){
        try{bitmap_values(int_array(values));}catch(const std::runtime_error&){continue;}
        throw std::runtime_error("invalid bitmap accepted");
    }
    need(bitmap_values(int_array({1,1,123})).back()==123&&!java.refs,"valid bitmap after JNI failures");
}
}
void check_lua_failures(){
    lua_pushliteral(lua,"sentinel");
    auto reject=[](const char* source,const char* expected){
        try{
            execute(source,"failure fixture",6);
            tick_status(lua);
        }catch(const std::runtime_error& error){
            need(std::string(error.what()).find(expected)!=std::string::npos,"unexpected Lua diagnostic");
            need(lua_gettop(lua)==1&&argument(lua,1)=="sentinel","error stack imbalance");
            return;
        }
        throw std::runtime_error("Lua failure accepted");
    };
    reject("error('original reason',0)","original reason");
    reject("error(setmetatable({}, {__tostring=function() error('secondary') end}))","Lua error (table)");
    reject("error(nil)","Lua error (nil)");
    reject("error(false)","Lua error (boolean)");
    reject("return 'blocked',77,0,'broken.mjo',0,false","blocked script=broken.mjo steps=77");
    reject("return nil,0,0,nil,0,false","invalid PLAYER_TICK status");
    execute("return 'finished',12,0,'ok.mjo',0,false","valid fixture",6);
    need(std::strcmp(tick_status(lua),"finished")==0&&lua_gettop(lua)==7,"valid tick lost results");
    lua_settop(lua,0);
}
void check_relocation_cache(){
    const uint8_t code[]={0x2c,8,0,0,0,0,0x2b,8,0x2b,8};
    std::vector<uint8_t> raw(32,0);
    std::memcpy(raw.data(),"MajiroObjV1.000",16);
    raw[28]=sizeof(code);
    raw.insert(raw.end(),std::begin(code),std::end(code));
    const std::vector<majiro::ScriptRelocation> repairs{{0,6,8}};
    const auto fixed=majiro::repair_script_jumps(raw,repairs);
    auto decode=[](const auto&){return std::string{};};
    const std::string digest(64,'b');
    const auto policy=std::getenv("MAJIRO_SCRIPT_PARSE_CACHE");
    const bool enabled=!policy||std::strcmp(policy,"0")!=0;
    for(int pass=0;pass<2;++pass)for(bool patched:{false,true}){
        if(patched)majiro::push_script(lua,"repair.mjo",fixed,digest,decode,repairs);
        else majiro::push_script(lua,"repair.mjo",raw,digest,decode);
        lua_getfield(lua,-1,"compact_parse_cached");
        need(lua_tointeger(lua,-1)==(pass&&enabled),"unexpected relocation cache ownership");
        lua_pop(lua,1);
        lua_getfield(lua,-1,"code");lua_pushinteger(lua,1);lua_gettable(lua,-2);
        lua_rawgeti(lua,-1,3);
        need(lua_tointeger(lua,-1)==(patched?8:6),"stale jump target from another relocation plan");
        lua_pop(lua,3); // Retain both original scripts while probing warm entries.
    }
    lua_settop(lua,0);
}
void check_save_transport(const std::string& every_byte){
    const auto name=std::string(64,'a')+".mjb";
    auto send=[](const std::string& request){
        lua_settop(lua,0);
        lua_pushlstring(lua,request.data(),request.size());
        return storage(lua);
    };
    need(send("save_read "+name)==1&&argument(lua,-1)=="OK absent","missing save chunk");
    for(const auto& bytes:std::vector<std::string>{"",every_byte,std::string(60000,'\xff')}){
        need(send("save_write "+name+"\n"+bytes)==1&&argument(lua,-1)=="OK","save write reply");
        need(env->chunks.at(name)==bytes+char(0),"save write changed binary bytes");
        for(char flag:{0,1}){
            env->chunks.at(name).back()=flag;
            need(send("save_read "+name)==2&&argument(lua,-2)=="OK data\n"+bytes&&
                 lua_isboolean(lua,-1)&&lua_toboolean(lua,-1)==flag,"save bytes or packed flag");
        }
    }
    auto reject=[&](const std::string& request){
        try{send(request);}catch(const std::runtime_error&){return;}
        throw std::runtime_error("malformed save transport accepted");
    };
    reject("save_write "+name+"\n"+std::string(60001,'x'));
    for(const auto& malformed:std::vector<std::string>{"","bad\x02",std::string(60002,0)}){
        env->chunks.at(name)=malformed;reject("save_read "+name);
    }
    for(const char* text:{"save_read index.mjs","pc_slots"})
        need(send(text)==1&&argument(lua,-1)=="OK text","legacy storage routing");
    env->chunks.clear();lua_settop(lua,0);
}
int guarded(lua_State* state,lua_CFunction callback){
    try{return callback(state);}catch(const std::exception& error){lua_pushstring(state,error.what());}
    return lua_error(state);
}
int host_script(lua_State* state){++parsed_scripts;return guarded(state,script);}
int host_resource(lua_State* state){return guarded(state,resource_text);}
int host_pin(lua_State* state){return guarded(state,pin_text_resource);}
int host_game_text(lua_State* state){
    try{bool found=false;auto raw=java_read(argument(state,1),false,&found);
        if(found)lua_pushlstring(state,reinterpret_cast<const char*>(raw.data()),raw.size());else lua_pushnil(state);return 1;
    }catch(const std::exception& error){lua_pushstring(state,error.what());}return lua_error(state);
}
int host_cp932(lua_State* state){
    try{auto value=argument(state,1);auto raw=convert({value.begin(),value.end()},"UTF-8","windows-31j");
        lua_pushlstring(state,raw.data(),raw.size());return 1;
    }catch(const std::exception& error){lua_pushstring(state,error.what());}return lua_error(state);
}
int host_decode(lua_State* state){
    try{auto value=argument(state,1);auto raw=convert({value.begin(),value.end()},"windows-31j","UTF-8");
        lua_pushlstring(state,raw.data(),raw.size());return 1;
    }catch(const std::exception& error){lua_pushstring(state,error.what());}return lua_error(state);
}
int host_hash(lua_State* state){
    return guarded(state,storage);
}
int host_names(lua_State* state){
    lua_newtable(state);int i=1;for(const auto& name:names){
        lua_pushlstring(state,name.data(),name.size());lua_rawseti(state,-2,i++);
    }return 1;
}
int host_patch_names(lua_State* state){
    lua_newtable(state);int i=1;
    for(const auto& layer:patch_layers)for(const auto& file:fs::directory_iterator(root/fs::u8path(layer.directory))){
        auto name=utf8(file.path().filename());if(!majiro::text_resource_member(name))continue;
        auto row=layer.directory+"\t"+name;lua_pushlstring(state,row.data(),row.size());lua_rawseti(state,-2,i++);
    }return 1;
}
int host_seal(lua_State*){text_snapshot_ready=true;return 0;}
int host_clear_cache(lua_State*){text_bytes.clear();return 0;}
int host_module(lua_State* state){
    auto path=argument(state,1);auto bytes=java_read(path,true);
    if(luaL_loadbuffer(state,reinterpret_cast<const char*>(bytes.data()),bytes.size(),path.c_str())||
        lua_pcall(state,0,1,0))return lua_error(state);
    return 1;
}
int host_asset(lua_State* state){
    auto bytes=java_read(argument(state,1),true);
    lua_pushlstring(state,reinterpret_cast<const char*>(bytes.data()),bytes.size());return 1;
}
int host_mode(lua_State* state){lua_pushstring(state,translation_mode.c_str());return 1;}
int host_configuration(lua_State* state){
    lua_getglobal(state,"PATCH_CONFIG_JSON");return 1;
}
void call(const std::string& code,int results=0){
    need(luaL_loadbuffer(lua,code.data(),code.size(),"fixture")==0,"fixture Lua parse");
    if(lua_pcall(lua,0,results,0))throw std::runtime_error(lua_tostring(lua,-1));
}
int wmain(int argc,wchar_t** argv){
    try{
        need(argc==3||argc==4,"usage: text_resource_probe project plan.lua [uncached]");
        if(argc==4)text_bytes.limit=0;
        project=argv[1];lua=luaL_newstate();luaL_openlibs(lua);
        std::vector<std::string> binary_hash_inputs={"",std::string("\0",1),
            std::string("a\0b\xff\x81",5),"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"};
        std::string every_byte;
        for(int value=0;value<256;++value){
            binary_hash_inputs.emplace_back(1,char(value));every_byte+=char(value);
        }
        binary_hash_inputs.push_back(every_byte);
        jni_probe::verify();
        check_lua_failures();
        check_relocation_cache();
        check_save_transport(every_byte);
        for(const auto& raw:binary_hash_inputs){
            const auto request="sha256\n"+raw;
            lua_pushlstring(lua,request.data(),request.size());
            need(storage(lua)==1,"storage hash did not return one value");
            need(argument(lua,-1)=="OK "+hash(raw),"binary storage hash differs from raw bytes");
            lua_settop(lua,0);
        }
        std::ifstream file(argv[2],std::ios::binary);std::string plan((std::istreambuf_iterator<char>(file)),{});
        call(plan,1);lua_setglobal(lua,"PLAN");
        call("return PLAN.root,PLAN.mode",2);translation_mode=argument(lua,-1);root=fs::u8path(argument(lua,-2));lua_settop(lua,0);
        call("return PLAN.layers",1);
        for(size_t i=1;i<=lua_objlen(lua,-1);++i){
            lua_rawgeti(lua,-1,int(i));patch_layers.push_back({field(lua,-1,"directory"),field(lua,-1,"kind"),field(lua,-1,"encoding")});
            lua_pop(lua,1);
        }lua_settop(lua,0);
        call("return PLAN.archives",1);
        for(size_t i=1;i<=lua_objlen(lua,-1);++i){
            lua_rawgeti(lua,-1,int(i));auto path=field(lua,-1,"path"),scope=field(lua,-1,"scope");lua_pop(lua,1);
            int fd=int(descriptors.size());descriptors.push_back(root/fs::u8path(path));
            auto archive=majiro::read_archive([fd](uint64_t at,uint8_t* out,size_t size){
                auto bytes=read_at(fd,at,size);std::copy(bytes.begin(),bytes.end(),out);
            },fs::file_size(descriptors.back()));
            size_t index=sources.size();sources.push_back({fd,path,scope});
            for(const auto& member:archive.members){
                auto name=convert({member.raw_name.begin(),member.raw_name.end()},"windows-31j","UTF-8");
                if(scope=="images"&&!majiro::image_archive_member(name))continue;
                members.emplace(key(name),Entry{index,member,name});
                if(majiro::text_resource_member(key(name)))names.insert(key(name));
            }
        }lua_settop(lua,0);
        for(const auto& path:fs::directory_iterator(root)){
            auto name=key(utf8(path.path().filename()));
            if(path.is_regular_file()){
                loose_names.insert(name);
                if(majiro::text_resource_member(name))names.insert(name);
            }
        }
        for(const auto& layer:patch_layers)for(const auto& path:fs::directory_iterator(root/fs::u8path(layer.directory))){
            auto name=key(utf8(path.path().filename()));if(path.is_regular_file()&&majiro::text_resource_member(name))names.insert(name);
        }
        lua_newtable(lua);
        auto bind=[](const char* name,lua_CFunction f){lua_pushcfunction(lua,f);lua_setfield(lua,-2,name);};
        bind("script",host_script);bind("resource_text",host_resource);bind("game_text",host_game_text);bind("pin_text_resource",host_pin);
        bind("cp932",host_cp932);bind("decode_bytes",host_decode);bind("storage",host_hash);
        bind("text_resource_names",host_names);bind("patch_resource_names",host_patch_names);bind("seal_text_resources",host_seal);
        bind("clear_snapshot_cache_for_test",host_clear_cache);
        bind("asset_text",host_asset);bind("text_mode",host_mode);bind("patch_configuration",host_configuration);
        lua_setglobal(lua,"HOST");lua_pushcfunction(lua,host_module);lua_setglobal(lua,"module");
        call(R"LUA(
          PATCH_CONFIG_JSON=module('runtime/majiro_json.lua').encode(PLAN.configuration)
          local boot=HOST.asset_text('runtime/player_boot.lua')
          local finish=assert(boot:find('local configuration=',1,true))
          -- The exact production boot prefix constructs, validates and seals.
          RES=assert(loadstring(boot:sub(1,finish-1)..'\nreturn resources'))()
          local codec=module('runtime/majiro_codec.lua')
          local VM=module('runtime/majiro_vm.lua')
          local ops=module('tables/opcodes.lua')
          executed=0;anchors=0
          if RES.text then
            for name,record in pairs(RES.text_data.scripts)do
              local source=HOST.script(name)
              if source.materialize then source:materialize()end
              local before=codec.encode(source.code)
              local invalid=codec.clone(source);invalid.source_sha256=string.rep('f',64)
              assert(not pcall(RES.text.apply,invalid)and codec.encode(invalid.code)==before)
              local changed=RES.text.apply(source)
              local trace={}
              local vm=VM.new{loader=function()return changed end,opcodes=ops,
                syscall=function()error('unexpected fixture syscall')end,
                text_ops={execute=function(_,kind,value)trace[#trace+1]={kind,value}end}}
              vm:begin(name)
              for _,entry in ipairs(record.entries)do
                vm:frame().index=assert(changed.positions[entry.offset])
                if entry.opcode==0x801 then vm:step();assert(vm:pop()==entry.value)
                else
                  trace={}
                  local steps=0
                  repeat vm:step();steps=steps+1;assert(steps<1000)
                  until vm:frame().script.code[vm:frame().index][1]==entry.resume_offset
                  local expected,at={},1
                  while true do
                    local ending=entry.value:find('\\n',at,true)
                    expected[#expected+1]={'text',ending and entry.value:sub(at,ending-1)or entry.value:sub(at)}
                    if not ending then break end
                    expected[#expected+1]={'proc'};expected[#expected+1]={'ctrl','n'};at=ending+2
                  end
                  assert(codec.encode(trace)==codec.encode(expected))
                end
                executed=executed+1
              end
              anchors=anchors+1
            end
          end
          if PLAN.test then assert(loadstring(PLAN.test))()end
        )LUA");
        // Exact identity uses content and owner scope; original and online agree.
        std::string identity="text-resources-v2\n"+std::string(translation_mode=="local"?"local":"original");
        for(const auto& row:text_snapshot)identity+="\n"+row.first+"\n"+row.second;
        auto source_hash=hash(identity);
        lua_getglobal(lua,"RES");lua_getfield(lua,-1,"identity");lua_pushstring(lua,source_hash.c_str());
        need(lua_pcall(lua,1,1,0)==0,"fixture identity");auto final_hash=argument(lua,-1);lua_settop(lua,0);
        lua_getglobal(lua,"executed");auto executed=lua_tointeger(lua,-1);lua_pop(lua,1);
        lua_getglobal(lua,"anchors");auto anchors=lua_tointeger(lua,-1);lua_pop(lua,1);
        // Changing only the owner, scope, or same-size digest is rejected.
        int rejected=0;
        for(const auto& name:names){
            majiro::TextSource source;auto bytes=read_member(name,&source);
            auto mutated=bytes;if(!mutated.empty())mutated.back()^=1;
            try{verify_text_resource(name,mutated,source);}catch(const std::exception&){++rejected;}
            source.scope="untyped_local";
            try{verify_text_resource(name,bytes,source);}catch(const std::exception&){++rejected;}
            break;
        }
        need(rejected==2,"stale resource checks failed");
        // A different archive owner is allowed only when its exact content
        // was pinned before launch. Unknown owners and modified bytes still fail.
        int alternatives=0;
        for(const auto& name:names){
            majiro::TextSource source;auto bytes=read_member(name,&source);
            source.path+=".verified-alternate";
            text_catalog[name].insert(majiro::text_resource_stamp(source,hash(bytes)));
            verify_text_resource(name,bytes,source);++alternatives;
            if(!bytes.empty()){
                bytes.back()^=1;
                try{verify_text_resource(name,bytes,source);}
                catch(const std::exception&){++alternatives;}
                need(alternatives==2,"changed verified alternative was accepted");
            }
            break;
        }
        std::cout<<"{\"status\":\"passed\",\"lua_failure_checks\":true,\"binary_save_checks\":true,\"binary_hash_cases\":"<<binary_hash_inputs.size()
          <<",\"scripts\":"<<parsed_scripts<<",\"resources\":"<<text_snapshot.size()
          <<",\"executed_replacements\":"<<executed<<",\"adapter_scripts\":"<<anchors
          <<",\"stale_rejections\":"<<rejected<<",\"identity\":\""<<final_hash
          <<"\",\"io\":{\"loose_bytes\":"<<file_bytes<<",\"archive_bytes\":"<<arc_bytes
          <<",\"loose_reads\":"<<file_reads<<",\"archive_reads\":"<<arc_reads
          <<",\"hash_bytes\":"<<hash_bytes<<",\"hash_calls\":"<<hash_calls
          <<",\"snapshot_bytes\":"<<text_bytes.bytes()<<"}}\n";
        lua_close(lua);return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<"\n";return 1;}
}
