#include "lua_script.hpp"
#include "majiro_core.hpp"
#include "majiro_opcodes.hpp"
#include "opcode_lookup.hpp"
extern "C" {
#include "lua.h"
#include "lauxlib.h"
}
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace majiro {
namespace {
uint16_t u16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
uint32_t u32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void number(lua_State* lua, const char* field, double value) {
    lua_pushnumber(lua, value); lua_setfield(lua, -2, field);
}
void text(lua_State* lua, const char* field, const std::string& value) {
    lua_pushlstring(lua, value.data(), value.size()); lua_setfield(lua, -2, field);
}
void crypt(std::vector<uint8_t>& code) {
    static const auto key = [] {
        std::array<uint8_t, 1024> bytes{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t value = i;
            for (unsigned n = 0; n < 8; ++n) value = (value >> 1) ^ ((value & 1) ? 0xEDB88320u : 0);
            for (unsigned n = 0; n < 4; ++n) bytes[i * 4 + n] = uint8_t(value >> (n * 8));
        }
        return bytes;
    }();
    for (size_t i = 0; i < code.size(); ++i) code[i] ^= key[i & 1023];
}
}
std::vector<uint8_t> repair_script_jumps(const std::vector<uint8_t>& data,
                                       const std::vector<ScriptRelocation>& repairs) {
    auto require = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    require(data.size() >= 32, "truncated patch MJO header");
    bool encrypted = std::memcmp(data.data(), "MajiroObjX1.000", 16) == 0;
    require(encrypted || std::memcmp(data.data(), "MajiroObjV1.000", 16) == 0
                      || std::memcmp(data.data(), "MjPlainBytecode", 16) == 0,
            "unsupported patch MJO signature");
    const uint64_t code_at = 32ull + uint64_t(u32(data.data() + 24)) * 8;
    require(code_at <= data.size(), "truncated patch MJO function table");
    const uint32_t size = u32(data.data() + code_at - 4);
    require(code_at + size == data.size(), "invalid patch MJO code size");
    require(repairs.size() <= 4096, "patch jump repair count limit");
    std::vector<uint8_t> code(data.begin() + size_t(code_at), data.end());
    if (encrypted) crypt(code);
    std::set<uint32_t> boundaries;
    size_t cursor=0,instruction=0;
    auto skip=[&](size_t count){
        if(cursor>code.size()||count>code.size()-cursor)
            throw std::runtime_error("truncated patch MJO instruction at offset "+std::to_string(instruction));
        cursor+=count;
    };
    auto word=[&](){skip(2);return u16(code.data()+cursor-2);};
    while(cursor<code.size()){
        instruction=cursor;
        boundaries.insert(uint32_t(cursor));
        uint16_t opcode=word();
        auto definition=opcode_definition(opcode);
        if(definition==kOpcodes.end())
            throw std::runtime_error("unknown patch MJO opcode "+std::to_string(opcode)+" at offset "+std::to_string(instruction));
        for(const char* field=definition->encoding;*field;++field){
            if(*field=='s'||*field=='t'){auto count=word();skip(count);}
            else if(*field=='c'){auto count=word();skip(size_t(count)*4);}
            else if(*field=='i'||*field=='h'||*field=='r'||*field=='j'||*field=='0')skip(4);
            else skip(2);
        }
    }
    std::set<uint32_t> used;
    for (const auto& repair : repairs) {
        require(used.insert(repair.offset).second, "duplicate patch jump repair");
        require(boundaries.count(repair.offset)!=0,"patch jump repair is not an instruction boundary");
        require(repair.offset <= code.size() && code.size() - repair.offset >= 6,
                "patch jump repair outside bytecode");
        auto p = code.data() + repair.offset;
        require(u16(p) == 0x82c, "patch jump opcode anchor changed");
        const int64_t next = int64_t(repair.offset) + 6;
        require(next + static_cast<int32_t>(u32(p + 2)) == repair.old_target,
                "patch jump target anchor changed");
        const int64_t relative = int64_t(repair.new_target) - next;
        require(repair.new_target < code.size() && relative >= std::numeric_limits<int32_t>::min()
                    && relative <= std::numeric_limits<int32_t>::max(), "invalid repaired jump target");
        for (unsigned n = 0; n < 4; ++n) p[2 + n] = uint8_t(uint32_t(relative) >> (8 * n));
    }
    if (encrypted) crypt(code);
    std::vector<uint8_t> result(data.begin(), data.begin() + size_t(code_at));
    result.insert(result.end(), code.begin(), code.end());
    // Strict parsing also checks that repaired targets are real instruction boundaries.
    read_script(result);
    return result;
}
namespace {
// Keep validated bytecode compact. Only a bounded working set of decoded
// rows belongs to Lua; offsets and strings remain in their original bytes.
// Dense slots avoid pathological sparse-table insertion/eviction. Small
// scripts retain at most their row count; large scripts use a bounded two-way
// cache so distant compositor functions do not repeatedly evict one another.
constexpr int row_cache_size=16384;
constexpr uint32_t invalid_branch_target=std::numeric_limits<uint32_t>::max();
struct ParsedCode {
    ScriptSummary checked;
    std::vector<uint8_t> bytes;
    std::vector<uint32_t> offsets;
    std::vector<uint32_t> branch_targets;
    std::vector<uint32_t> switch_targets;
    std::string function_directory;
    size_t retained_bytes() const {
        return bytes.capacity()
            +offsets.capacity()*sizeof(uint32_t)
            +branch_targets.capacity()*sizeof(uint32_t)
            +switch_targets.capacity()*sizeof(uint32_t)
            +function_directory.capacity();
    }
};
void build_branch_tables(ParsedCode& parsed) {
    const size_t count=parsed.offsets.size();
    parsed.branch_targets.assign(count,invalid_branch_target);
    parsed.switch_targets.clear();
    const auto resolve=[&](int64_t target)->uint32_t {
        if(target<0||target>4294967295ll)return invalid_branch_target;
        const auto found=std::lower_bound(parsed.offsets.begin(),parsed.offsets.end(),uint32_t(target));
        if(found==parsed.offsets.end()||*found!=uint32_t(target))return invalid_branch_target;
        const size_t idx=size_t(found-parsed.offsets.begin());
        if(idx>=invalid_branch_target)return invalid_branch_target;
        return uint32_t(idx);
    };
    const uint8_t* base=parsed.bytes.data();
    const size_t code_size=parsed.bytes.size();
    for(size_t i=0;i<count;++i){
        const uint32_t offset=parsed.offsets[i];
        if(offset>code_size||code_size-offset<2)continue;
        const uint8_t* bytes=base+offset;
        const uint16_t opcode=u16(bytes);
        const auto definition=opcode_definition(opcode);
        if(definition==kOpcodes.end())continue;
        if(definition->encoding[0]=='j'&&definition->encoding[1]=='\0'){
            if(code_size-offset<6)continue;
            const int64_t target=int64_t(offset)+6+int32_t(u32(bytes+2));
            parsed.branch_targets[i]=resolve(target);
        }else if(opcode==0x850){
            if(code_size-offset<4)continue;
            const uint16_t choices=u16(bytes+2);
            if(!choices||size_t(choices)*4>code_size-offset-4)continue;
            if(parsed.switch_targets.size()>=invalid_branch_target)continue;
            parsed.branch_targets[i]=uint32_t(parsed.switch_targets.size());
            for(unsigned c=0;c<choices;++c){
                const unsigned relative_at=4+4*c;
                const int64_t target=int64_t(offset)+relative_at+4+int32_t(u32(bytes+relative_at));
                parsed.switch_targets.push_back(resolve(target));
            }
        }
    }
    parsed.switch_targets.shrink_to_fit();
}
std::string sorted_functions(const uint8_t* data,uint32_t count) {
    constexpr size_t width=8;
    uint32_t i=1;
    while(i<count&&u32(data+size_t(i-1)*width)<=u32(data+size_t(i)*width))++i;
    if(i>=count)return std::string(reinterpret_cast<const char*>(data),size_t(count)*width);
    std::vector<uint32_t> order(count);
    for(i=0;i<count;++i)order[i]=i;
    // Preserve the first on-disk definition for equal function hashes.
    std::stable_sort(order.begin(),order.end(),[&](uint32_t left,uint32_t right){
        return u32(data+size_t(left)*width)<u32(data+size_t(right)*width);
    });
    std::string directory;
    directory.reserve(order.size()*width);
    for(const auto index:order)directory.append(reinterpret_cast<const char*>(data+size_t(index)*width),width);
    return directory;
}
struct CompactCode {
    std::shared_ptr<const ParsedCode> parsed;
    std::function<std::string(const std::vector<uint8_t>&)> decode;
    std::vector<uint32_t> cached_indices;
    std::vector<uint8_t> next_way;
    int cache_ways=1;
};
int compact_gc(lua_State* lua) {
    static_cast<CompactCode*>(lua_touserdata(lua,1))->~CompactCode();return 0;
}
int script_field(lua_State* lua) {
    if (lua_type(lua, 2) != LUA_TSTRING || std::strcmp(lua_tostring(lua, 2), "functions") != 0)
        return 0;
    size_t size;
    const auto* raw = reinterpret_cast<const uint8_t*>(lua_tolstring(lua, lua_upvalueindex(1), &size));
    lua_createtable(lua, static_cast<int>(size/8), 0);
    for (size_t i = 0; i < size; i += 8) {
        lua_createtable(lua, 2, 0);
        lua_pushnumber(lua, u32(raw+i)); lua_rawseti(lua, -2, 1);
        lua_pushnumber(lua, u32(raw+i+4)); lua_rawseti(lua, -2, 2);
        lua_rawseti(lua, -2, static_cast<int>(i/8+1));
    }
    lua_pushvalue(lua, 2); lua_pushvalue(lua, -2); lua_rawset(lua, 1);
    return 1;
}
int compact_length(lua_State* lua) {
    lua_pushinteger(lua,static_cast<CompactCode*>(lua_touserdata(lua,1))->parsed->offsets.size());return 1;
}
int compact_position(lua_State* lua) {
    auto& data=*static_cast<CompactCode*>(lua_touserdata(lua,lua_upvalueindex(1)));
    const double key=lua_tonumber(lua,2);
    if(lua_type(lua,2)!=LUA_TNUMBER||key<0||key>4294967295.0||key!=uint32_t(key))return 0;
    auto found=std::lower_bound(data.parsed->offsets.begin(),data.parsed->offsets.end(),uint32_t(key));
    if(found==data.parsed->offsets.end()||*found!=uint32_t(key))return 0;
    // Branch and call targets are immutable. After the first checked lookup,
    // ordinary Lua table access can stay inside a LuaJIT trace.
    lua_pushvalue(lua,2);lua_pushinteger(lua,found-data.parsed->offsets.begin()+1);
    lua_rawset(lua,1);
    lua_pushinteger(lua,found-data.parsed->offsets.begin()+1);return 1;
}
// Migration only needs the last line opcode before each legacy text offset.
// Walk the checked instruction boundaries without decoding text or filling
// the VM's two-way execution cache. The caller yields between slices.
int compact_readmark_slice(lua_State* lua) {
    const auto& code=*static_cast<CompactCode*>(luaL_checkudata(lua,1,"majiro.compact_code"))->parsed;
    const auto first=luaL_checkinteger(lua,2);
    const auto maximum=luaL_checknumber(lua,3);
    luaL_checktype(lua,4,LUA_TTABLE);
    bool have_line=!lua_isnoneornil(lua,5);
    int line=have_line?int(luaL_checkinteger(lua,5)):0;
    if(first<1||size_t(first)>code.offsets.size()+1)return luaL_error(lua,"invalid readmark cursor");
    size_t row=size_t(first)-1;
    const size_t end=std::min(row+128,code.offsets.size());
    lua_newtable(lua);
    for(;row<end&&code.offsets[row]<=maximum;++row){
        const auto offset=code.offsets[row];
        const auto* bytes=code.bytes.data()+offset;
        const auto opcode=u16(bytes);
        if(opcode==0x83a){
            line=int16_t(u16(bytes+2));
            have_line=true;
        }else if(opcode==0x840&&have_line){
            lua_pushnumber(lua,offset);
            lua_rawget(lua,4);
            if(lua_isnil(lua,-1)){lua_pop(lua,1);continue;}
            lua_pushinteger(lua,line);
            lua_rawset(lua,-3);
        }
    }
    if(have_line)lua_pushinteger(lua,line);else lua_pushnil(lua);
    if(row<code.offsets.size()&&code.offsets[row]<=maximum)lua_pushinteger(lua,row+1);
    else lua_pushnil(lua);
    return 3;
}
// PC restore needs the first persistent st.i for a few resource globals.
// Walk validated instruction boundaries without decoding unrelated dialogue.
int compact_global_assignments(lua_State* lua) {
    const auto& code=*static_cast<CompactCode*>(luaL_checkudata(lua,1,"majiro.compact_code"))->parsed;
    luaL_checktype(lua,2,LUA_TTABLE);
    lua_newtable(lua);
    for(auto it=code.offsets.rbegin();it!=code.offsets.rend();++it){
        const auto* op=code.bytes.data()+*it;
        if(u16(op)!=0x1b0 || (u16(op+2)&0xe0)!=0)continue;
        const auto hash=u32(op+4);
        lua_pushnumber(lua,hash);lua_rawget(lua,2);
        const bool wanted=lua_toboolean(lua,-1);
        lua_pop(lua,1);
        if(wanted){
            lua_pushnumber(lua,hash);lua_pushnumber(lua,*it);lua_rawset(lua,-3);
        }
    }
    return 1;
}
int compact_pc_type_hints(lua_State* lua) {
    const auto& code=*static_cast<CompactCode*>(luaL_checkudata(lua,1,"majiro.compact_code"))->parsed;
    luaL_checktype(lua,2,LUA_TTABLE);
    for(auto offset:code.offsets){
        const auto* op=code.bytes.data()+offset;
        const auto opcode=u16(op);
        if(opcode!=0x802 && (opcode<0x1b0 || opcode>0x1cf))continue;
        const auto flags=u16(op+2);
        const int scope=(flags>>5)&7;
        if(scope>2)continue;
        lua_rawgeti(lua,2,scope);
        luaL_checktype(lua,-1,LUA_TTABLE);
        lua_pushnumber(lua,u32(op+4));lua_pushinteger(lua,(flags>>8)&7);
        lua_rawset(lua,-3);lua_pop(lua,1);
    }
    return 0;
}
void compact_row(lua_State* lua,CompactCode& data,size_t index) {
    const auto& code=data.parsed->bytes;
    size_t cursor=data.parsed->offsets[index];
    const auto offset=cursor;
    uint16_t opcode=u16(code.data()+cursor);cursor+=2;
    auto definition=opcode_definition(opcode);
    lua_createtable(lua,6,0);
    lua_pushnumber(lua,offset);lua_rawseti(lua,-2,1);
    lua_pushnumber(lua,opcode);lua_rawseti(lua,-2,2);
    int operand=3;
    for(const char* field=definition->encoding;*field;++field,++operand){
        if(*field=='s'||*field=='t'){
            const auto length=u16(code.data()+cursor);cursor+=2;
            if(*field=='s'){
                const auto value=data.decode(std::vector<uint8_t>(code.begin()+cursor,code.begin()+cursor+length-1));
                lua_pushlstring(lua,value.data(),value.size());
            }else{
                lua_createtable(lua,length,0);
                for(unsigned i=0;i<length;++i){lua_pushinteger(lua,code[cursor+i]);lua_rawseti(lua,-2,i+1);}
            }
            cursor+=length;
        }else if(*field=='c'){
            const auto count=u16(code.data()+cursor);cursor+=2;
            lua_createtable(lua,count,0);
            for(unsigned i=0;i<count;++i){
                const auto relative=int32_t(u32(code.data()+cursor));cursor+=4;
                lua_pushnumber(lua,double(int64_t(cursor)+relative));lua_rawseti(lua,-2,i+1);
            }
        }else if(*field=='r'){
            const auto bits=u32(code.data()+cursor);cursor+=4;
            float value;std::memcpy(&value,&bits,4);lua_pushnumber(lua,value);
        }else if(*field=='j'){
            const auto relative=int32_t(u32(code.data()+cursor));cursor+=4;
            lua_pushnumber(lua,double(int64_t(cursor)+relative));
        }else if(*field=='i'){
            lua_pushnumber(lua,int32_t(u32(code.data()+cursor)));cursor+=4;
        }else if(*field=='h'||*field=='0'){
            lua_pushnumber(lua,u32(code.data()+cursor));cursor+=4;
        }else if(*field=='o'){
            lua_pushinteger(lua,int16_t(u16(code.data()+cursor)));cursor+=2;
        }else{lua_pushinteger(lua,u16(code.data()+cursor));cursor+=2;}
        lua_rawseti(lua,-2,operand);
    }
}
int compact_index(lua_State* lua) {
    try{
        auto& data=*static_cast<CompactCode*>(lua_touserdata(lua,1));
        const double index=lua_tonumber(lua,2);
        if(lua_type(lua,2)!=LUA_TNUMBER||index<1||index>data.parsed->offsets.size()||index!=size_t(index))return 0;
        const auto set=data.cache_ways==1?size_t(index)-1:
            (size_t(index)-1)%(data.cached_indices.size()/2);
        int slot=int(set*data.cache_ways)+1;
        lua_getfenv(lua,1);lua_getfield(lua,-1,"execution_code");
        for(int way=0;way<data.cache_ways;++way){
            if(data.cached_indices[size_t(slot-1+way)]==size_t(index)){
                lua_rawgeti(lua,-1,slot+way);
                if(lua_istable(lua,-1))return 1;
                lua_pop(lua,1);slot+=way;goto decode_row;
            }
        }
        if(data.cache_ways==2){slot+=data.next_way[set];data.next_way[set]^=1;}
decode_row:
        compact_row(lua,data,size_t(index)-1);
        lua_pushvalue(lua,-1);lua_rawseti(lua,-3,slot);
        lua_getfield(lua,-3,"execution_indices");lua_pushinteger(lua,int(index));lua_rawseti(lua,-2,slot);lua_pop(lua,1);
        data.cached_indices[slot-1]=size_t(index);
        return 1;
    }catch(const std::exception& error){return luaL_error(lua,"compact bytecode: %s",error.what());}
}
int compact_materialize(lua_State* lua) {
    try{
        lua_getfield(lua,1,"code");
        if(!lua_isuserdata(lua,-1))return 0;
        auto& data=*static_cast<CompactCode*>(lua_touserdata(lua,-1));
        lua_createtable(lua,data.parsed->offsets.size(),0);
        for(size_t i=0;i<data.parsed->offsets.size();++i){compact_row(lua,data,i);lua_rawseti(lua,-2,i+1);}
        lua_setfield(lua,1,"code");
        // Patches own mutable rows and positions after materialization.
        lua_pushnil(lua);lua_setfield(lua,1,"execution_code");
        lua_pushnil(lua);lua_setfield(lua,1,"execution_indices");
        lua_pushnil(lua);lua_setfield(lua,1,"execution_capacity");
        lua_pushnil(lua);lua_setfield(lua,1,"execution_ways");
        lua_pushnil(lua);lua_setfield(lua,1,"execution_sets");
        lua_pushnil(lua);lua_setfield(lua,1,"execution_mask");
        lua_pushnil(lua);lua_setfield(lua,1,"readmark_slice");
        lua_pushnil(lua);lua_setfield(lua,1,"global_assignments");
        lua_pushnil(lua);lua_setfield(lua,1,"pc_type_hints");
        lua_pushnil(lua);lua_setfield(lua,1,"positions");return 0;
    }catch(const std::exception& error){return luaL_error(lua,"materialize bytecode: %s",error.what());}
}
std::pair<std::shared_ptr<const ParsedCode>,bool> parsed_script(
        const std::string& name,const std::string& sha256,const std::vector<uint8_t>& data,
        const std::vector<ScriptRelocation>& repairs) {
    const char* cache_policy=std::getenv("MAJIRO_SCRIPT_PARSE_CACHE");
    const bool cacheable=sha256.size()==64&&std::all_of(sha256.begin(),sha256.end(),[](char value){
        return(value>='0'&&value<='9')||(value>='a'&&value<='f');
    })&&(!cache_policy||cache_policy[0]!='0'||cache_policy[1]!='\0');
    struct Entry { std::weak_ptr<const ParsedCode> code; size_t bytes; };
    static std::mutex mutex;
    static std::unordered_map<std::string,Entry> cache;
    static size_t cache_bytes=0;
    // The source digest names the original file. Different verified repair
    // plans for those same bytes must not share decoded jumps.
    std::string key=name+'\n'+sha256;
    for(const auto& repair:repairs){
        key+=':';
        key+=std::to_string(repair.offset);
        key+='=';
        key+=std::to_string(repair.new_target);
    }
    auto purge=[&]{
        for(auto it=cache.begin();it!=cache.end();) {
            if(!it->second.code.expired()) { ++it;continue; }
            cache_bytes-=it->second.bytes;it=cache.erase(it);
        }
    };
    if(cacheable) {
        std::lock_guard<std::mutex> lock(mutex);purge();
        auto found=cache.find(key);
        if(found!=cache.end()) {
            auto existing=found->second.code.lock();
            if(existing)return {existing,true};
        }
    }
    auto parsed=std::make_shared<ParsedCode>();
    try{
        parsed->checked=read_script(data,&parsed->offsets,&parsed->bytes);
    }catch(const std::runtime_error& error){
        throw std::runtime_error(name+": "+error.what());
    }
    build_branch_tables(*parsed);
    parsed->function_directory=sorted_functions(data.data()+28,parsed->checked.functions);
    if(cacheable) {
        const size_t bytes=parsed->retained_bytes();
        std::lock_guard<std::mutex> lock(mutex);purge();
        auto found=cache.find(key);
        if(found!=cache.end()) {
            auto existing=found->second.code.lock();
            if(existing)return {existing,true};
        }
        if(cache.size()<16&&bytes<=16*1024*1024&&cache_bytes+bytes<=16*1024*1024) {
            cache.emplace(key,Entry{parsed,bytes});cache_bytes+=bytes;
        }
    }
    return {parsed,false};
}
#include "native_vm.inc"
}
int native_vm_run(lua_State* lua) { return compact_vm_run(lua); }
void push_script(lua_State* lua, const std::string& name, const std::vector<uint8_t>& data,
                 const std::string& sha256,
                 const std::function<std::string(const std::vector<uint8_t>&)>& decode) {
    push_script(lua,name,data,sha256,decode,{});
}
void push_script(lua_State* lua, const std::string& name, const std::vector<uint8_t>& data,
                 const std::string& sha256,
                 const std::function<std::string(const std::vector<uint8_t>&)>& decode,
                 const std::vector<ScriptRelocation>& repairs) {
    auto parsed_result=parsed_script(name,sha256,data,repairs);
    auto& parsed=parsed_result.first;
    const auto& checked=parsed->checked;
    lua_newtable(lua);
    number(lua, "schema", 1); text(lua, "name", name); text(lua, "source_sha256", sha256);
    number(lua, "main", checked.main); number(lua, "line_count", u32(data.data() + 20));
    number(lua, "code_size", parsed->bytes.size());
    number(lua,"compact_parse_cached",parsed_result.second?1:0);
    text(lua, "function_directory", parsed->function_directory);
    // Legacy callers that enumerate rows still receive the original on-disk order.
    lua_newtable(lua);
    lua_pushlstring(lua, reinterpret_cast<const char*>(data.data()+28), size_t(checked.functions)*8);
    lua_pushcclosure(lua, script_field, 1); lua_setfield(lua, -2, "__index");
    lua_setmetatable(lua, -2);
    // Normal scripts use the compact representation. Patch adapters explicitly
    // materialize mutable rows before applying verified edits.
    auto* compact=new(lua_newuserdata(lua,sizeof(CompactCode))) CompactCode;
    if(luaL_newmetatable(lua,"majiro.compact_code")){
        lua_pushcfunction(lua,compact_gc);lua_setfield(lua,-2,"__gc");
        lua_pushcfunction(lua,compact_index);lua_setfield(lua,-2,"__index");
        lua_pushcfunction(lua,compact_length);lua_setfield(lua,-2,"__len");
    }
    lua_setmetatable(lua,-2);lua_newtable(lua);lua_setfenv(lua,-2);
    compact->parsed=parsed;compact->decode=decode;
    // Both execution tables have fixed dense keys. The VM checks the stored
    // instruction index before using a row; misses use the original userdata.
    // Raw inspection and execution share this same bounded decoded working set.
    const int cache_capacity=int(std::max(size_t(1),std::min(size_t(row_cache_size),compact->parsed->offsets.size())));
    compact->cache_ways=compact->parsed->offsets.size()>size_t(row_cache_size)?2:1;
    compact->cached_indices.resize(size_t(cache_capacity),0);
    if(compact->cache_ways==2)compact->next_way.resize(size_t(cache_capacity/2),0);
    lua_createtable(lua,cache_capacity,0);
    lua_getfenv(lua,-2);lua_pushvalue(lua,-2);lua_setfield(lua,-2,"execution_code");lua_pop(lua,1);
    lua_setfield(lua,-3,"execution_code");
    lua_createtable(lua,cache_capacity,0);
    lua_getfenv(lua,-2);lua_pushvalue(lua,-2);lua_setfield(lua,-2,"execution_indices");lua_pop(lua,1);
    lua_setfield(lua,-3,"execution_indices");
    lua_pushinteger(lua,cache_capacity);lua_setfield(lua,-3,"execution_capacity");
    lua_pushinteger(lua,compact->cache_ways);lua_setfield(lua,-3,"execution_ways");
    const int sets=cache_capacity/compact->cache_ways;
    lua_pushinteger(lua,sets);lua_setfield(lua,-3,"execution_sets");
    if(compact->cache_ways==2&&(sets&(sets-1))==0){
        lua_pushinteger(lua,sets-1);lua_setfield(lua,-3,"execution_mask");
    }
    lua_newtable(lua);lua_newtable(lua);lua_pushvalue(lua,-3);
    lua_pushcclosure(lua,compact_position,1);lua_setfield(lua,-2,"__index");
    lua_setmetatable(lua,-2);lua_setfield(lua,-3,"positions");
    lua_setfield(lua,-2,"code");
    number(lua,"compact_native_bytes",compact->cached_indices.capacity()*sizeof(uint32_t)+compact->next_way.capacity());
    number(lua,"compact_shared_bytes",parsed->retained_bytes());
    lua_pushcfunction(lua,compact_readmark_slice);lua_setfield(lua,-2,"readmark_slice");
    lua_pushcfunction(lua,compact_global_assignments);lua_setfield(lua,-2,"global_assignments");
    lua_pushcfunction(lua,compact_pc_type_hints);lua_setfield(lua,-2,"pc_type_hints");
    lua_pushcfunction(lua,compact_materialize);lua_setfield(lua,-2,"materialize");
}
}
