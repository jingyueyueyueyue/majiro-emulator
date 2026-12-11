#pragma once
#include <cstdint>
#include <memory>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>
#include "pixel_effects.hpp"
#include "screen_present.hpp"

namespace majiro::render {
struct Texture {
    enum class UploadOrigin { asset, dynamic, cpu_barrier, count };
    uint64_t identity=0;
    int width=0,height=0;
    std::shared_ptr<const std::vector<uint8_t>> rgba;
    UploadOrigin upload_origin=UploadOrigin::dynamic;
    int source_page=0;
};
struct GlyphPosition {
    int slot=0,x=0,y=0;
    bool operator==(const GlyphPosition& other) const {
        return slot==other.slot&&x==other.x&&y==other.y;
    }
};
struct GlyphBatch {
    std::vector<GlyphPosition> positions;
    int scale=1;
    bool operator==(const GlyphBatch& other) const {
        return scale==other.scale&&positions==other.positions;
    }
};
struct Draw {
    Texture texture;
    float sx=0,sy=0,sw=0,sh=0,x=0,y=0,w=0,h=0;
    bool blend=true;
    // Integer pixel programs use raw source/mask bytes. Color modulation is
    // evaluated on the GPU; recoloring a page never duplicates its texture.
    enum Kind { composite=0,copy=1,modulated=2,glyph_foreground=3,glyph_outline=4,extcopy=5,glyph_batch=6 };
    int kind=composite,mode=0,anti=0;
    uint32_t color=0xffffffffu;
    Texture mask;
    bool source_alpha=false,effective_alpha=false;
    int left=0,top=0,right=0,bottom=0,offset_x=0,offset_y=0;
    // A scaled axis is sampled with the same double expression as the CPU.
    // The small tables avoid shader float precision changing nearest texels.
    std::vector<int32_t> samples_x,samples_y;
    std::shared_ptr<const GlyphBatch> glyphs;
};
// Immutable after publication. Textures own their bytes across page release,
// slot reuse, a device reset and a producer advancing to the following frame.
struct DisplayList {
    int width=0,height=0;
    uint32_t clear=0;
    uint64_t revision=0;
    std::vector<Draw> draws;
};

// Compare the inputs used by IntegerDisplay. Rebuilt snapshots can contain
// the same bytes even when the producer assigned a fresh texture identity.
inline bool same_display_inputs(const DisplayList& a,const DisplayList& b) {
    if(a.width!=b.width||a.height!=b.height||((a.clear^b.clear)&0xffffffu)||
       a.draws.size()!=b.draws.size())return false;
    const auto same_texture=[](const Texture& x,const Texture& y){
        return x.width==y.width&&x.height==y.height&&
            (x.rgba==y.rgba||(x.rgba&&y.rgba&&(x.identity==y.identity||*x.rgba==*y.rgba)));
    };
    const auto draw_fields=[](const Draw& d){
        return std::tie(d.kind,d.mode,d.anti,d.color,d.source_alpha,d.effective_alpha,
            d.left,d.top,d.right,d.bottom,d.offset_x,d.offset_y,d.samples_x,d.samples_y);
    };
    return std::equal(a.draws.begin(),a.draws.end(),b.draws.begin(),[&](const Draw& x,const Draw& y){
        const bool same_glyphs=x.glyphs==y.glyphs||(x.glyphs&&y.glyphs&&*x.glyphs==*y.glyphs);
        return draw_fields(x)==draw_fields(y)&&same_glyphs&&same_texture(x.texture,y.texture)&&same_texture(x.mask,y.mask);
    });
}

// A clear-only scene or final full copy gives an exact black classification
// from the existing CPU snapshot. Blended/composited output can be unknown.
inline std::optional<bool> display_black(const DisplayList& list) {
    if(list.draws.empty())return (list.clear&0xffffffu)==0;
    const auto& draw=list.draws.back();
    if(draw.kind!=Draw::copy||draw.left!=0||draw.top!=0||draw.right!=list.width||
       draw.bottom!=list.height||!draw.samples_x.empty()||draw.texture.width!=list.width||
       draw.texture.height!=list.height||draw.offset_x||draw.offset_y)return std::nullopt;
    const auto& bytes=*draw.texture.rgba;
    for(size_t at=0;at<bytes.size();at+=4)
        if(bytes[at]||bytes[at+1]||bytes[at+2])return false;
    return true;
}

inline bool sample_axis(std::vector<int32_t>& samples,int destination,int source,int begin,int extent,
                        double position,double scale,bool centered) {
    if(destination<=0||source<=0||!std::isfinite(position)||!std::isfinite(scale)||scale==0||extent<=0)
        return false;
    const double origin=centered?extent/2.0:0;
    samples.assign(size_t(destination),-1);
    for(int p=0;p<destination;++p){
        const double value=(p+0.5-position)/scale+origin;
        if(value>=0&&value<extent){
            const double pixel=double(begin)+std::floor(value);
            if(pixel>=0&&pixel<source)samples[size_t(p)]=int32_t(pixel);
        }
    }
    return true;
}
inline void unit_rectangle(Draw& draw,int destination_w,int destination_h,int sx,int sy,
                           int width,int height,int x,int y) {
    const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(x)});
    const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(y)});
    const int64_t right=std::min({int64_t(width),int64_t(draw.texture.width)-sx,int64_t(destination_w)-x});
    const int64_t bottom=std::min({int64_t(height),int64_t(draw.texture.height)-sy,int64_t(destination_h)-y});
    draw.left=int(int64_t(x)+left);draw.top=int(int64_t(y)+top);
    draw.right=int(int64_t(x)+std::max(left,right));draw.bottom=int(int64_t(y)+std::max(top,bottom));
    if(right>left&&bottom>top){draw.offset_x=int(int64_t(sx)-x);draw.offset_y=int(int64_t(sy)-y);}
}

inline int glyph_outline_rows(int width){return (256+width-1)/width;}
inline void materialize_glyph_batch(const Draw& draw,int width,std::vector<uint8_t>& pixels,bool opaque){
    const auto& glyphs=*draw.glyphs;
    const int scale=glyphs.scale,edge=16*scale;
    const unsigned alpha=draw.color>>24;
    const auto& atlas=*draw.texture.rgba;
    const auto* outline=atlas.data()+size_t(draw.texture.width)*
        (draw.texture.height-glyph_outline_rows(draw.texture.width))*4;
    constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
    for(const auto& glyph:glyphs.positions){
        const int atlas_x=(glyph.slot%64)*edge,atlas_y=(glyph.slot/64)*edge;
        for(int pass=0;pass<9;++pass){
            const int64_t dx=int64_t(glyph.x)+offsets[pass][0]*scale-draw.offset_x;
            const int64_t dy=int64_t(glyph.y)+offsets[pass][1]*scale-draw.offset_y;
            const int64_t left=std::max<int64_t>(draw.left,dx),right=std::min<int64_t>(draw.right,dx+edge);
            const int64_t top=std::max<int64_t>(draw.top,dy),bottom=std::min<int64_t>(draw.bottom,dy+edge);
            for(int64_t y=top;y<bottom;++y)for(int64_t x=left;x<right;++x){
                const int sx=atlas_x+int(x-dx),sy=atlas_y+int(y-dy);
                const auto from=(size_t(sy/2)*draw.texture.width+sx)*4+2*(sy%2);
                const unsigned source_alpha=atlas[from+(pass!=8)];
                const unsigned anti=255-source_alpha*alpha/255;
                if(anti==255)continue;
                const auto* rgb=outline+source_alpha*4;
                auto* dest=pixels.data()+(size_t(y)*width+x)*4;
                for(int c=0;c<4;++c){
                    const unsigned value=pass==8?uint8_t((draw.color|0xff000000u)>>(c*8)):
                        (c==3?source_alpha:rgb[c]);
                    dest[c]=uint8_t(anti==0?value:(unsigned(dest[c])*(anti+1)+value*(256-anti))>>8);
                }
                if(opaque)dest[3]=255;
            }
        }
    }
}
// Only used when a later legacy home-offset needs the preceding GPU client
// border. Normal GPU frames retain the immutable list without CPU composition.
inline std::vector<uint8_t> materialize(const DisplayList& list,bool opaque=true){
#ifdef MAJIRO_PIXELS_DISABLE_C11
    const bool force_opaque=false;
#else
    const bool force_opaque=opaque;
#endif
    const auto raw_copy=[](const Draw& draw){
        return draw.kind==Draw::copy&&!draw.mask.rgba&&draw.samples_x.empty()&&draw.samples_y.empty();
    };
    std::vector<uint8_t> pixels;
    auto draw_at=list.draws.begin();
    if(draw_at!=list.draws.end()&&raw_copy(*draw_at)&&draw_at->left==0&&draw_at->top==0&&
       draw_at->right==list.width&&draw_at->bottom==list.height&&draw_at->offset_x==0&&draw_at->offset_y==0&&
       draw_at->texture.width==list.width&&draw_at->texture.height==list.height){
        if(force_opaque){
            pixels.resize(draw_at->texture.rgba->size());
            majiro::screen::copy_opaque(pixels.data(),draw_at->texture.rgba->data(),pixels.size());
        }else pixels=*draw_at->texture.rgba;
        ++draw_at;
    }else{
        pixels.resize(size_t(list.width)*list.height*4);
        for(size_t at=0;at<pixels.size();at+=4){pixels[at]=uint8_t(list.clear);pixels[at+1]=uint8_t(list.clear>>8);pixels[at+2]=uint8_t(list.clear>>16);pixels[at+3]=255;}
    }
    for(;draw_at!=list.draws.end();++draw_at){
        const auto& draw=*draw_at;
        if(draw.kind==Draw::glyph_batch){
            materialize_glyph_batch(draw,list.width,pixels,force_opaque);
            continue;
        }
        const bool linear_modulation=draw.kind==Draw::modulated&&draw.samples_x.empty()&&draw.samples_y.empty();
        const bool linear_blend=draw.kind==Draw::extcopy&&draw.samples_x.empty()&&draw.samples_y.empty()&&
            (!draw.mask.rgba||draw.effective_alpha);
        // The integer shader samples an unmapped 1×1 texture at (0,0).
        const bool solid=draw.texture.width==1&&draw.texture.height==1&&
            draw.samples_x.empty()&&draw.samples_y.empty();
        if(!solid&&(raw_copy(draw)||linear_blend||linear_modulation)){
            if(draw.left>=draw.right||draw.top>=draw.bottom)continue;
            if(linear_blend&&draw.anti==255)continue;
            const auto row_width=size_t(draw.right-draw.left);
            for(int y=draw.top;y<draw.bottom;++y){
                const auto from=(size_t(y+draw.offset_y)*draw.texture.width+draw.left+draw.offset_x)*4;
                const auto to=(size_t(y)*list.width+draw.left)*4;
                auto* destination=pixels.data()+to;
                const auto* source=draw.texture.rgba->data()+from;
                if(linear_modulation){
                    if(draw.mask.rgba)raster::modulated_blit<true>(destination,source,draw.mask.rgba->data()+from,row_width,draw.color);
                    else raster::modulated_blit<false>(destination,source,nullptr,row_width,draw.color);
                }else if(linear_blend&&draw.mask.rgba)
                    raster::blend_masked<true>(destination,source,draw.mask.rgba->data()+from,row_width,unsigned(draw.anti));
                else if(linear_blend&&draw.source_alpha)
                    raster::blend_masked<false>(destination,source,nullptr,row_width,unsigned(draw.anti));
                else if(linear_blend&&draw.anti>0)
                    raster::blend_constant(destination,source,row_width*4,unsigned(draw.anti));
                else
                    std::copy_n(source,row_width*4,destination);
                if(force_opaque)majiro::screen::copy_opaque(destination,destination,row_width*4);
            }
            continue;
        }
        for(int y=draw.top;y<draw.bottom;++y)for(int x=draw.left;x<draw.right;++x){
            const int sx=solid?0:draw.samples_x.empty()?x+draw.offset_x:draw.samples_x[size_t(x)];
            const int sy=solid?0:draw.samples_y.empty()?y+draw.offset_y:draw.samples_y[size_t(y)];
            if(sx<0||sy<0)continue;
            const size_t from=(size_t(sy)*draw.texture.width+sx)*4,to=(size_t(y)*list.width+x)*4;
            unsigned s[4];for(int c=0;c<4;++c)s[c]=(*draw.texture.rgba)[from+c];
            auto* d=pixels.data()+to;
            const unsigned alpha=draw.mask.rgba?255u-(*draw.mask.rgba)[from]:s[3];
            unsigned anti=unsigned(draw.anti);
            if(draw.kind==Draw::copy){if(draw.source_alpha||draw.mask.rgba)s[3]=alpha;for(int c=0;c<4;++c)d[c]=uint8_t(s[c]);
                if(force_opaque)d[3]=255;continue;}
            if(draw.kind==Draw::modulated){anti=255-(alpha*((draw.color&255)+1)>>8);for(int c=0;c<3;++c)s[c]=s[c]*(((draw.color>>((c+1)*8))&255)+1)>>8;s[3]=alpha;}
            else if(draw.kind==Draw::glyph_foreground||draw.kind==Draw::glyph_outline){anti=255-alpha*(draw.color>>24)/255;
                if(draw.kind==Draw::glyph_foreground){for(int c=0;c<3;++c)s[c]=(draw.color>>(c*8))&255;s[3]=255;}}
            else if(draw.kind==Draw::composite&&(draw.mode==1||draw.mode==3||draw.mode==4)){
                for(int c=0;c<(draw.mode==3?3:4);++c){const unsigned value=d[c];
                    if(draw.mode==1)d[c]=uint8_t(std::min(255u,value+(anti==0?s[c]:s[c]*(255-anti)>>8)));
                    else if(draw.mode==3)d[c]=uint8_t(((((s[c]+1)*value>>8)*(255-anti))+value*(anti+1))>>8);
                    else d[c]=uint8_t(anti==0?std::max(value,s[c]):(std::max(value,s[c])*(256-anti)+value*anti)>>8);}
                if(force_opaque)d[3]=255;
                continue;
            }else{
                anti+=(draw.source_alpha||draw.mask.rgba)?255-alpha:0;
                if(anti>=255||((draw.source_alpha||draw.mask.rgba)&&draw.anti>0&&anti>=254))continue;
                if(draw.effective_alpha)s[3]=alpha;
            }
            if(anti>=255)continue;
            for(int c=0;c<4;++c)d[c]=uint8_t(anti==0?s[c]:(unsigned(d[c])*(anti+1)+s[c]*(256-anti))>>8);
            if(force_opaque)d[3]=255;
        }
    }
#ifdef MAJIRO_PIXELS_DISABLE_C11
    if(opaque)for(size_t n=3;n<pixels.size();n+=4)pixels[n]=255;
#endif
    return pixels;
}
}
