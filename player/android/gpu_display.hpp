#if defined(__ANDROID__) || defined(MAJIRO_GLES3_TEST)
#pragma once
#include "gles3_display.hpp"
namespace majiro::android_host {
class ResidentDisplay : public Gles3Display {
public:
    static constexpr size_t budget=majiro::render::IntegerDisplay::budget;
    uint64_t& uploads=pixels.uploads;
    uint64_t& uploaded_bytes=pixels.uploaded_bytes;
    uint64_t& frames=pixels.frames;
    uint64_t& draws=pixels.draws;
    uint64_t& evictions=pixels.evictions;
    size_t bytes()const{return pixels.bytes();}
};
}

#else
#pragma once
#include "../core/display_list.hpp"
#include <SDL3/SDL.h>
#include <map>
#include <set>
#include <string>

namespace majiro::android_host {
// All methods execute on the SDL owner thread. Producer snapshots own their
// source bytes, so a reset can upload a retained list without consulting Lua.
class ResidentDisplay {
    struct Entry { SDL_Texture* texture=nullptr; size_t bytes=0; uint64_t used=0; };
    std::map<uint64_t,Entry> entries_;
    size_t bytes_=0;
    uint64_t clock_=0;
public:
    static constexpr size_t budget=128u*1024*1024;
    uint64_t uploads=0,uploaded_bytes=0,frames=0,draws=0,evictions=0;
    void invalidate(){for(auto& entry:entries_)SDL_DestroyTexture(entry.second.texture);entries_.clear();bytes_=0;}
    size_t bytes()const{return bytes_;}
    // SDL renders directly to the window and has no retained integer target.
    bool draw(SDL_Renderer* renderer,const majiro::render::DisplayList& list,std::string& error,bool /*prepared*/=false){
        std::set<uint64_t> pinned;
        size_t required=0;
        for(const auto& draw:list.draws){
            const auto& t=draw.texture;
            if(!t.rgba||t.width<=0||t.height<=0||uint64_t(t.width)*t.height*4!=t.rgba->size()){
                error="GPU source dimensions invalid";return false;
            }
            if(pinned.insert(t.identity).second)required+=t.rgba->size();
        }
        if(required>budget){error="GPU frame exceeds resident texture budget";return false;}
        auto check=[&](bool ok){if(!ok)error=SDL_GetError();return ok;};
        for(const auto& draw:list.draws){
            const auto& t=draw.texture;
            if(entries_.count(t.identity))continue;
            while(bytes_+t.rgba->size()>budget){
                auto victim=entries_.end();
                for(auto it=entries_.begin();it!=entries_.end();++it)
                    if(!pinned.count(it->first)&&(victim==entries_.end()||it->second.used<victim->second.used))victim=it;
                if(victim==entries_.end()){error="GPU resident cache exhausted";return false;}
                SDL_DestroyTexture(victim->second.texture);bytes_-=victim->second.bytes;entries_.erase(victim);++evictions;
            }
            auto texture=SDL_CreateTexture(renderer,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_STATIC,t.width,t.height);
            if(!texture){error=SDL_GetError();return false;}
            if(!check(SDL_SetTextureScaleMode(texture,SDL_SCALEMODE_NEAREST))||
               !check(SDL_UpdateTexture(texture,nullptr,t.rgba->data(),t.width*4))){SDL_DestroyTexture(texture);return false;}
            entries_.emplace(t.identity,Entry{texture,t.rgba->size(),++clock_});bytes_+=t.rgba->size();
            ++uploads;uploaded_bytes+=t.rgba->size();
        }
        if(!check(SDL_SetRenderDrawColor(renderer,uint8_t(list.clear),uint8_t(list.clear>>8),uint8_t(list.clear>>16),255))||
           !check(SDL_RenderClear(renderer)))return false;
        for(const auto& draw:list.draws){
            auto& entry=entries_.at(draw.texture.identity);entry.used=++clock_;
            const SDL_FRect source{draw.sx,draw.sy,draw.sw,draw.sh},destination{draw.x,draw.y,draw.w,draw.h};
            if(!check(SDL_SetTextureBlendMode(entry.texture,draw.blend?SDL_BLENDMODE_BLEND:SDL_BLENDMODE_NONE))||
               !check(SDL_RenderTexture(renderer,entry.texture,&source,&destination)))return false;
            ++draws;
        }
        if(!check(SDL_RenderPresent(renderer)))return false;
        ++frames;return true;
    }
};
}

#endif
