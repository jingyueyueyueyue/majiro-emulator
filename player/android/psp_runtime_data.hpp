#pragma once
// Included inside game_host.cpp's host namespace, after the Lua/JNI helpers.
std::optional<majiro::psp::RuntimeData> psp_runtime_data;
int psp_data(lua_State* state){
    if(!psp_runtime_data)psp_runtime_data.emplace(read_member("psp_runtime_data.bin"));
    auto& data=*psp_runtime_data;
    const auto action=psp_movie_integer(state,1,0);
    const auto value=psp_movie_integer(state,2);
    std::string result;
    if(action==0)result=data.chunk(value);
    else if(action==1){lua_pushinteger(state,data.byte(value));return 1;}
    else if(action==2){lua_pushinteger(state,data.u16(value));return 1;}
    else if(action==3)result=data.text(value);
    else if(action==4)result=data.byte_hex(value);
    else if(action>=5&&action<=7)result=data.lookup(action-5,value);
    else throw std::runtime_error("unknown PSP runtime data action");
    lua_pushlstring(state,result.data(),result.size());return 1;
}
