#pragma once
#include <cmath>
#include "../core/standard_platform_clock.hpp"
struct PspClockState {majiro::psp::ClockState words{};double revision=-1;};
PspClockState& psp_clock_state(lua_State* state,int array){
    const int saved=lua_gettop(state);if(array<0)array=saved+array+1;
    lua_getfield(state,LUA_REGISTRYINDEX,"psp.clock_cache");
    if(lua_isnil(state,-1)){
        lua_pop(state,1);lua_newtable(state);lua_newtable(state);text_field(state,"__mode","k");
        lua_setmetatable(state,-2);lua_pushvalue(state,-1);lua_setfield(state,LUA_REGISTRYINDEX,"psp.clock_cache");
    }
    const int cache=lua_gettop(state);lua_pushvalue(state,array);lua_gettable(state,cache);
    auto* clock=static_cast<PspClockState*>(lua_touserdata(state,-1));
    if(!clock){lua_pop(state,1);clock=new(lua_newuserdata(state,sizeof(PspClockState)))PspClockState;
        lua_pushvalue(state,array);lua_pushvalue(state,-2);lua_settable(state,cache);}
    lua_settop(state,saved);return *clock;
}
struct PspTexture {std::vector<uint32_t> pixels;int width=0,height=0;double revision=0;};
int psp_texture_gc(lua_State* state){static_cast<PspTexture*>(lua_touserdata(state,1))->~PspTexture();return 0;}
PspTexture& psp_texture(lua_State* state,int array,int width,int height){
    const int saved=lua_gettop(state);
    if(array<0)array=saved+array+1;
    lua_getfield(state,LUA_REGISTRYINDEX,"psp.texture_cache");
    if(lua_isnil(state,-1)){
        lua_pop(state,1);lua_newtable(state);lua_newtable(state);text_field(state,"__mode","k");
        lua_setmetatable(state,-2);lua_pushvalue(state,-1);lua_setfield(state,LUA_REGISTRYINDEX,"psp.texture_cache");
    }
    const int cache=lua_gettop(state);
    lua_pushvalue(state,array);lua_gettable(state,cache);
    lua_getfield(state,array,"revision");const double revision=lua_tonumber(state,-1);lua_pop(state,1);
    auto* texture=static_cast<PspTexture*>(lua_touserdata(state,-1));
    if(!texture){
        lua_pop(state,1);texture=new(lua_newuserdata(state,sizeof(PspTexture)))PspTexture;
        if(luaL_newmetatable(state,"psp.texture")){lua_pushcfunction(state,psp_texture_gc);lua_setfield(state,-2,"__gc");}
        lua_setmetatable(state,-2);lua_pushvalue(state,array);lua_pushvalue(state,-2);lua_settable(state,cache);
    }
    if(texture->width!=width||texture->height!=height||texture->revision!=revision){
        need(width>0&&height>0&&uint64_t(width)*height<=16u*1024*1024,"invalid PSP texture dimensions");
        lua_getfield(state,array,"values");need(lua_istable(state,-1),"PSP texture values missing");
        std::vector<uint32_t> pixels(size_t(width)*height);
        for(size_t n=0;n<pixels.size();++n){lua_rawgeti(state,-1,n);
            need(lua_isnumber(state,-1),"PSP texture pixel missing");pixels[n]=uint32_t(int64_t(lua_tonumber(state,-1)));lua_pop(state,1);}
        texture->pixels=std::move(pixels);texture->width=width;texture->height=height;texture->revision=revision;
    }
    lua_settop(state,saved);return *texture;
}
int psp_raster(lua_State* state){
    const auto action=argument(state,1);
    if(action=="clock"){
        need(lua_istable(state,2),"standard clock arguments missing");
        auto parameter=[&](int index){lua_rawgeti(state,2,index);
            const double value=lua_tonumber(state,-1);
            need(lua_type(state,-1)==LUA_TNUMBER&&value>=INT32_MIN&&value<=INT32_MAX&&value==std::floor(value),
                "standard clock integer required");lua_pop(state,1);return int32_t(value);};
        const int operation=parameter(2);
        const auto a=parameter(3),b=parameter(4),c=parameter(5),now=parameter(6);
        lua_rawgeti(state,2,1);need(lua_istable(state,-1),"standard clock array missing");
        lua_getfield(state,-1,"dims");need(lua_istable(state,-1),"standard clock dimensions missing");
        lua_rawgeti(state,-1,1);need(lua_tointeger(state,-1)==majiro::psp::ClockWords,"standard clock state width");lua_pop(state,2);
        auto& cached=psp_clock_state(state,-1);
        lua_getfield(state,-1,"revision");const double revision=lua_tonumber(state,-1);lua_pop(state,1);
        lua_getfield(state,-1,"values");need(lua_istable(state,-1),"standard clock values missing");
        if(cached.revision!=revision){
          for(int n=0;n<majiro::psp::ClockWords;++n){lua_rawgeti(state,-1,n);
            if(!lua_isnil(state,-1)){const double value=lua_tonumber(state,-1);
                need(lua_type(state,-1)==LUA_TNUMBER&&value>=INT32_MIN&&value<=INT32_MAX&&value==std::floor(value),"standard clock state integer");
                cached.words[n]=int32_t(value);}else cached.words[n]=0;lua_pop(state,1);}
          cached.revision=revision;
        }
        const auto before=cached.words;
        const auto result=majiro::psp::standard_clock(cached.words,operation,a,b,c,now);
        if(!majiro::psp::clock_read_only(operation))
            for(int n=0;n<majiro::psp::ClockWords;++n)if(before[n]!=cached.words[n]){
                lua_pushinteger(state,cached.words[n]);lua_rawseti(state,-2,n);}
        lua_settop(state,2);lua_pushinteger(state,result);return 1;
    }
    if(action=="cache"){
        const int width=psp_movie_integer(state,3,1),height=psp_movie_integer(state,4,1);
        auto pixels=majiro::pixels::rgba_texture(psp_movie_integer(state,2,1),width,height);
        lua_newtable(state);text_field(state,"kind","array");number_field(state,"element_type",0);
        lua_newtable(state);lua_pushinteger(state,pixels.size());lua_rawseti(state,-2,1);lua_setfield(state,-2,"dims");
        lua_createtable(state,pixels.size(),0);
        for(size_t n=0;n<pixels.size();++n){lua_pushnumber(state,int32_t(pixels[n]));lua_rawseti(state,-2,n);}
        lua_setfield(state,-2,"values");
        auto& cached=psp_texture(state,-1,width,height);cached.pixels=std::move(pixels);
        return 1;
    }
    if(action=="ellipse"){
        need(lua_istable(state,2),"PSP ellipse arguments missing");
        auto parameter=[&](int index,int minimum){
            lua_rawgeti(state,2,index);need(lua_isnumber(state,-1),"PSP ellipse parameter required");
            const double value=lua_tonumber(state,-1);lua_pop(state,1);
            need(value>=minimum&&value<=2147483647.0&&value==std::floor(value),"PSP ellipse parameter range");return int(value);
        };
        const int record=parameter(2,0),dest=parameter(3,1),scale=parameter(4,1);
        need(record<1024&&scale<=4,"PSP ellipse record/scale outside bounds");
        lua_rawgeti(state,2,1);need(lua_istable(state,-1),"PSP ellipse record array missing");
        lua_getfield(state,-1,"values");need(lua_istable(state,-1),"PSP ellipse record values missing");lua_remove(state,-2);
        auto field=[&](int offset){
            lua_rawgeti(state,-1,record*32+offset);need(lua_isnumber(state,-1),"PSP ellipse field missing");
            const double value=lua_tonumber(state,-1);lua_pop(state,1);
            need(value>=INT32_MIN&&value<=INT32_MAX&&value==std::floor(value),"PSP ellipse field integer required");return int(value);
        };
        need(field(0)==1,"PSP ellipse source kind differs");
        float center_x=0;
#if __has_include("psp_math.generated.hpp")
        int phase=uint16_t(int64_t(field(4))*65536/360);if(phase>=32768)phase-=65536;
        float angle=float(phase);angle=angle*3.141592025756836f;angle=angle*3.0517578125e-5f;
        center_x=majiro::psp_math::real(majiro::psp_math::evaluate(majiro::psp_math::word(angle),false));
        center_x=center_x*float(field(24));center_x=center_x+float(field(8));
#else
        need(false,"PSP exact trigonometry unavailable");
#endif
        const float center_y=float(field(10)),width=float(field(18)),height=float(field(20));
        const int alpha=field(22)&255;
        constexpr float ring[9][2]={
            {1.0f,0.0f},{0x1.6a09eap-1f,0x1.6a09e2p-1f},{0x1.5110b4p-22f,1.0f},
            {-0x1.6a09dcp-1f,0x1.6a09f2p-1f},{-1.0f,0x1.5110b4p-21f},
            {-0x1.6a09f8p-1f,-0x1.6a09d4p-1f},{-0x1.f9990ep-21f,-1.0f},
            {0x1.6a09ccp-1f,-0x1.6a0aap-1f},{1.0f,0.0f}};
        std::array<majiro::pixels::TriangleVertex,9> vertices;
        for(size_t sector=0;sector<vertices.size();++sector){
            float x=ring[sector][0]*width;
            float y=ring[sector][1]*height;
            vertices[sector]={x+center_x,y+center_y,float(alpha)};
        }
        majiro::pixels::fill_triangle_fan(dest,scale,{center_x,center_y,255.0f},vertices,0xFFFFFF);
        lua_settop(state,2);lua_pushinteger(state,0);return 1;
    }
    if(action=="glyph9_batch"){
        need(lua_istable(state,2),"PSP glyph batch arguments missing");
        auto parameter=[&](int index,int minimum){
            lua_rawgeti(state,2,index);
            if(lua_type(state,-1)!=LUA_TNUMBER)throw std::runtime_error("PSP glyph batch parameter "+
                std::to_string(index)+" has type "+lua_typename(state,lua_type(state,-1)));
            const double value=lua_tonumber(state,-1);lua_pop(state,1);
            need(value>=minimum&&value<=2147483647.0&&value==std::floor(value),"PSP glyph batch parameter range");
            return int(value);
        };
        const int base=parameter(2,0),count=parameter(3,0);
        need(count<=1024&&base<=24576-count*3,"PSP glyph batch outside cache");
        lua_rawgeti(state,2,1);need(lua_istable(state,-1),"PSP glyph batch array missing");
        lua_getfield(state,-1,"values");need(lua_istable(state,-1),"PSP glyph batch values missing");lua_remove(state,-2);
        auto integer=[&](int index){
            lua_rawgeti(state,-1,index);need(lua_isnumber(state,-1),"PSP glyph batch value missing");
            const double value=lua_tonumber(state,-1);lua_pop(state,1);
            need(value>=INT32_MIN&&value<=4294967295.0&&value==std::floor(value),"PSP glyph batch integer required");
            return int64_t(value);
        };
        const int y=parameter(4,INT32_MIN),color=parameter(5,INT32_MIN);
        const int alpha=parameter(6,0),dest=parameter(7,1),white=parameter(8,1);
        const int black=parameter(9,1),scale=parameter(10,1);
        need(scale<=4,"PSP glyph batch scale");
        std::array<majiro::pixels::GlyphPlacement,1024> glyphs;
        size_t visible=0;
        for(int n=count-1;n>=0;--n){
            int actual_y=uint16_t(int64_t(y)+integer(base+n*3+2));
            if(actual_y>=32768)actual_y-=65536;
            if(actual_y<6||actual_y>265)continue;
            const int64_t physical_x=integer(base+n*3+1)*scale;
            const int physical_y=actual_y*scale;
            const auto slot=integer(base+n*3);
            need(slot>=0&&slot<8192&&physical_x>=INT32_MIN&&physical_x<=INT32_MAX,"PSP glyph placement bounds");
            glyphs[visible++]={int(slot),int(physical_x),physical_y};
        }
        majiro::pixels::glyph9_batch(dest,white,black,glyphs.data(),visible,uint32_t(color),alpha,scale);
        lua_settop(state,2);lua_pushinteger(state,0);return 1;
    }
    need(action=="quad"&&lua_istable(state,2),"invalid PSP quad command");
    auto integer=[&](int index){lua_rawgeti(state,2,index);const auto value=lua_tonumber(state,-1);
        need(lua_isnumber(state,-1)&&value>=INT32_MIN&&value<=INT32_MAX&&value==int32_t(value),"invalid PSP quad integer");
        lua_pop(state,1);return int(value);};
    const int dest=integer(1),scale=integer(11),w=integer(3),h=integer(4);
    need(scale>=1&&scale<=4&&w>0&&h>0&&w<=32768/scale&&h<=32768/scale,"PSP quad dimensions");
    const auto color=uint32_t(integer(6));
    const int left=integer(7),top=integer(8),right=integer(9),bottom=integer(10);
    lua_rawgeti(state,2,2);need(lua_istable(state,-1),"PSP texture array missing");
    auto& texture=psp_texture(state,-1,w*scale,h*scale);lua_pop(state,1);
    lua_rawgeti(state,2,5);need(lua_istable(state,-1),"PSP vertex array missing");lua_getfield(state,-1,"values");
    std::array<float,12> points;
    for(int n=0;n<12;++n){lua_rawgeti(state,-1,n);need(lua_isnumber(state,-1),"PSP vertex missing");
        points[n]=float(lua_tonumber(state,-1));lua_pop(state,1);}
    const auto result=majiro::pixels::projected_quad(dest,texture.pixels,w*scale,h*scale,points,color,left,top,right,bottom,scale);
    if(!result){lua_pushnil(state);return 1;}
    lua_newtable(state);for(int n=0;n<2;++n){lua_pushnumber(state,(*result)[n]);lua_rawseti(state,-2,n+1);}return 1;
}
