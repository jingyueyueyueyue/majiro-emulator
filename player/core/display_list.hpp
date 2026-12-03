#pragma once
#include <cstdint>
#include <memory>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace majiro::render {
struct Texture {
    uint64_t identity=0;
    int width=0,height=0;
    std::shared_ptr<const std::vector<uint8_t>> rgba;
};
struct Draw {
    Texture texture;
    float sx=0,sy=0,sw=0,sh=0,x=0,y=0,w=0,h=0;
    bool blend=true;
    // Integer pixel programs use raw source/mask bytes. Color modulation is
    // evaluated on the GPU; recoloring a page never duplicates its texture.
    enum Kind { composite=0,copy=1,modulated=2,glyph_foreground=3,glyph_outline=4,extcopy=5 };
    int kind=composite,mode=0,anti=0;
    uint32_t color=0xffffffffu;
    Texture mask;
    bool source_alpha=false,effective_alpha=false;
    int left=0,top=0,right=0,bottom=0,offset_x=0,offset_y=0;
    // A scaled axis is sampled with the same double expression as the CPU.
    // The small tables avoid shader float precision changing nearest texels.
    std::vector<int32_t> samples_x,samples_y;
};
// Immutable after publication. Textures own their bytes across page release,
// slot reuse, a device reset and a producer advancing to the following frame.
struct DisplayList {
    int width=0,height=0;
    uint32_t clear=0;
    uint64_t revision=0;
    std::vector<Draw> draws;
};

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

// Only used when a later legacy home-offset needs the preceding GPU client
// border. Normal GPU frames retain the immutable list without CPU composition.
inline std::vector<uint8_t> materialize(const DisplayList& list){
    std::vector<uint8_t> pixels(size_t(list.width)*list.height*4);
    for(size_t at=0;at<pixels.size();at+=4){pixels[at]=uint8_t(list.clear);pixels[at+1]=uint8_t(list.clear>>8);pixels[at+2]=uint8_t(list.clear>>16);pixels[at+3]=255;}
    for(const auto& draw:list.draws){
        for(int y=draw.top;y<draw.bottom;++y)for(int x=draw.left;x<draw.right;++x){
            const int sx=draw.samples_x.empty()?x+draw.offset_x:draw.samples_x[size_t(x)];
            const int sy=draw.samples_y.empty()?y+draw.offset_y:draw.samples_y[size_t(y)];
            if(sx<0||sy<0)continue;
            const size_t from=(size_t(sy)*draw.texture.width+sx)*4,to=(size_t(y)*list.width+x)*4;
            unsigned s[4];for(int c=0;c<4;++c)s[c]=(*draw.texture.rgba)[from+c];
            auto* d=pixels.data()+to;
            const unsigned alpha=draw.mask.rgba?255u-(*draw.mask.rgba)[from]:s[3];
            unsigned anti=unsigned(draw.anti);
            if(draw.kind==Draw::copy){if(draw.source_alpha||draw.mask.rgba)s[3]=alpha;for(int c=0;c<4;++c)d[c]=uint8_t(s[c]);continue;}
            if(draw.kind==Draw::modulated){anti=255-(alpha*((draw.color&255)+1)>>8);for(int c=0;c<3;++c)s[c]=s[c]*(((draw.color>>((c+1)*8))&255)+1)>>8;s[3]=alpha;}
            else if(draw.kind==Draw::glyph_foreground||draw.kind==Draw::glyph_outline){anti=255-alpha*(draw.color>>24)/255;
                if(draw.kind==Draw::glyph_foreground){for(int c=0;c<3;++c)s[c]=(draw.color>>(c*8))&255;s[3]=255;}}
            else if(draw.kind==Draw::composite&&(draw.mode==1||draw.mode==3||draw.mode==4)){
                for(int c=0;c<(draw.mode==3?3:4);++c){const unsigned value=d[c];
                    if(draw.mode==1)d[c]=uint8_t(std::min(255u,value+(anti==0?s[c]:s[c]*(255-anti)>>8)));
                    else if(draw.mode==3)d[c]=uint8_t(((((s[c]+1)*value>>8)*(255-anti))+value*(anti+1))>>8);
                    else d[c]=uint8_t(anti==0?std::max(value,s[c]):(std::max(value,s[c])*(256-anti)+value*anti)>>8);}
                continue;
            }else{
                anti+=(draw.source_alpha||draw.mask.rgba)?255-alpha:0;
                if(anti>=255||((draw.source_alpha||draw.mask.rgba)&&draw.anti>0&&anti>=254))continue;
                if(draw.effective_alpha)s[3]=alpha;
            }
            if(anti>=255)continue;
            for(int c=0;c<4;++c)d[c]=uint8_t(anti==0?s[c]:(unsigned(d[c])*(anti+1)+s[c]*(256-anti))>>8);
        }
    }
    for(size_t n=3;n<pixels.size();n+=4)pixels[n]=255;
    return pixels;
}
}
