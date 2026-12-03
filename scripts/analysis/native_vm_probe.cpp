#include "lua_script.hpp"
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
#include <iostream>
#include <stdexcept>
#include <vector>
int fixture(lua_State* state) {
  try {
    size_t size=0;const char* raw=luaL_checklstring(state,1,&size);
    std::vector<uint8_t> bytes(raw,raw+size);
    majiro::push_script(state,"native-fixture.mjo",bytes,"fixture",[](const auto& text){
        return std::string(text.begin(),text.end());
    });
    return 1;
  }catch(const std::exception& error){return luaL_error(state,"native fixture: %s",error.what());}
}
int main(int argc,char** argv) {
    auto* state=luaL_newstate();luaL_openlibs(state);
    try {
        if(argc!=3)throw std::runtime_error("expected source root and Lua checks");
        lua_pushstring(state,argv[1]);lua_setglobal(state,"PROJECT_ROOT");
        lua_pushcfunction(state,fixture);lua_setglobal(state,"PUSH_SCRIPT");
        lua_pushcfunction(state,majiro::native_vm_run);lua_setglobal(state,"NATIVE_RUN");
        if(luaL_dofile(state,argv[2]))throw std::runtime_error(lua_tostring(state,-1));
        lua_close(state);return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';lua_close(state);return 1;}
}
