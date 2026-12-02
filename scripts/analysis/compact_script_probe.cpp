#include "lua_script.hpp"
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <stdexcept>

uint64_t fingerprint=14695981039346656037ull;
void byte(unsigned char value){fingerprint=(fingerprint^value)*1099511628211ull;}
void hash_value(lua_State* state,int index){
    if(index<0)index=lua_gettop(state)+index+1;
    const int kind=lua_type(state,index);
    if(kind==LUA_TNUMBER){
        byte('n');double value=lua_tonumber(state,index);unsigned char bits[8];
        std::memcpy(bits,&value,8);for(auto part:bits)byte(part);
    }else if(kind==LUA_TSTRING){
        byte('s');size_t length;const auto* value=lua_tolstring(state,index,&length);
        for(size_t n=0;n<length;++n)byte(value[n]);byte(0);
    }else if(kind==LUA_TTABLE){
        byte('[');for(size_t n=1;n<=lua_objlen(state,index);++n){
            lua_rawgeti(state,index,n);hash_value(state,-1);lua_pop(state,1);
        }byte(']');
    }else throw std::runtime_error("unexpected decoded operand");
}
int main(int argc,char** argv){
    try{
        if(argc!=2)throw std::runtime_error("expected MJO path");
        std::ifstream input(argv[1],std::ios::binary);
        if(!input)throw std::runtime_error("cannot read MJO");
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        auto* state=luaL_newstate();luaL_openlibs(state);
        const auto baseline=lua_gc(state,LUA_GCCOUNT,0);
        majiro::push_script(state,"fixture.mjo",bytes,"fixture",[](const auto& raw){
            return std::string(raw.begin(),raw.end());
        });
        lua_setglobal(state,"SCRIPT");
        if(luaL_dostring(state,R"lua(
            assert(rawget(SCRIPT,'functions')==nil)
            local directory=SCRIPT.function_directory
            local rows=SCRIPT.functions
            assert(rawget(SCRIPT,'functions')==rows and #directory==8*#rows)
            local ordered={}
            for i=1,#rows do ordered[i]=i end
            table.sort(ordered,function(a,b)
                local left,right=rows[a][1],rows[b][1]
                return left<right or left==right and a<b
            end)
            local function u32(at)
                local a,b,c,d=directory:byte(at,at+3)
                return a+b*256+c*65536+d*16777216
            end
            for i,index in ipairs(ordered) do
                assert(u32(8*i-7)==rows[index][1] and u32(8*i-3)==rows[index][2])
            end
            SCRIPT.functions=nil
        )lua"))throw std::runtime_error(lua_tostring(state,-1));
        if(luaL_dostring(state,"return #SCRIPT.code"))throw std::runtime_error(lua_tostring(state,-1));
        const auto rows=size_t(lua_tonumber(state,-1));lua_pop(state,1);
        lua_getglobal(state,"SCRIPT");lua_getfield(state,-1,"code");
        byte('[');
        for(size_t n=1;n<=rows;++n){
            lua_pushinteger(state,n);lua_gettable(state,-2);hash_value(state,-1);lua_pop(state,1);
        }
        byte(']');lua_settop(state,0);lua_gc(state,LUA_GCCOLLECT,0);
        const auto compact=lua_gc(state,LUA_GCCOUNT,0)-baseline;
        if(luaL_dostring(state,"SCRIPT:materialize(); assert(SCRIPT.execution_mask==nil)"))
            throw std::runtime_error(lua_tostring(state,-1));
        lua_gc(state,LUA_GCCOLLECT,0);
        const auto eager=lua_gc(state,LUA_GCCOUNT,0)-baseline;
        std::cout<<"{\"rows\":"<<rows<<",\"digest\":\""<<std::hex<<std::setw(16)
                 <<std::setfill('0')<<fingerprint<<std::dec<<"\",\"compact_lua_kib\":"<<compact
                 <<",\"eager_lua_kib\":"<<eager<<",\"mjo_bytes\":"<<bytes.size()<<"}\n";
        lua_close(state);return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
