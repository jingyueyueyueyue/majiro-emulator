#pragma once
#include "pixel_blend.hpp"
#include <algorithm>
#include <stdexcept>
#include <vector>

namespace majiro::screen {
// Completed client pixels are opaque, including the alpha lanes copied from
// indexed, masked or partially transparent backing pages.
inline void copy_opaque(uint8_t* destination,const uint8_t* source,size_t bytes) {
    size_t at=0;
#if defined(__ARM_NEON)
    const auto alpha=vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
    for(;at+16<=bytes;at+=16)vst1q_u8(destination+at,vorrq_u8(vld1q_u8(source+at),alpha));
#elif defined(__SSE2__) || defined(_M_X64)
    const auto alpha=_mm_set1_epi32(int(0xff000000u));
    for(;at+16<=bytes;at+=16){
        const auto color=_mm_loadu_si128(reinterpret_cast<const __m128i*>(source+at));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(destination+at),_mm_or_si128(color,alpha));
    }
#endif
    for(;at<bytes;at+=4){std::memcpy(destination+at,source+at,4);destination[at+3]=255;}
}
inline void opaque_black(uint8_t* destination,size_t bytes) {
    size_t at=0;
#if defined(__ARM_NEON)
    const auto black=vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
    for(;at+16<=bytes;at+=16)vst1q_u8(destination+at,black);
#elif defined(__SSE2__) || defined(_M_X64)
    const auto black=_mm_set1_epi32(int(0xff000000u));
    for(;at+16<=bytes;at+=16)_mm_storeu_si128(reinterpret_cast<__m128i*>(destination+at),black);
#endif
    for(;at<bytes;at+=4){destination[at]=destination[at+1]=destination[at+2]=0;destination[at+3]=255;}
}

class ZoomFrame {
    std::vector<size_t> columns_;
    int mapped_width_=0,mapped_zoom_=0;
public:
    void compose(std::vector<uint8_t>& destination,const std::vector<uint8_t>& source,
                 int width,int height,int zoom) {
        if(width<=0||height<=0||zoom<=0||source.size()!=size_t(width)*height*4||&source==&destination)
            throw std::runtime_error("invalid screen zoom buffers");
        destination.resize(source.size());
        const int left=(width-zoom)/2,top=(height-zoom)/2;
        const int x0=std::max(0,left),x1=std::min(width,left+zoom);
        const int y0=std::max(0,top),y1=std::min(height,top+zoom);
        if(mapped_width_!=width||mapped_zoom_!=zoom){
            columns_.resize(size_t(width));
            for(int x=x0;x<x1;++x)columns_[x]=size_t(int64_t(x-left)*width/zoom)*4;
            mapped_width_=width;mapped_zoom_=zoom;
        }
        // Fill exposed borders once. The sample rectangle replaces all bytes
        // inside it; this also handles zooms larger than the client dimensions.
        const size_t stride=size_t(width)*4;
        for(int y=0;y<y0;++y)opaque_black(destination.data()+size_t(y)*stride,stride);
        for(int y=y1;y<height;++y)opaque_black(destination.data()+size_t(y)*stride,stride);
        int previous_source_y=-1;
        for(int y=y0;y<y1;++y){
            auto* row=destination.data()+size_t(y)*stride;
            const int sy=int(int64_t(y-top)*height/zoom);
            if(sy==previous_source_y){std::memcpy(row,row-stride,stride);continue;}
            opaque_black(row,size_t(x0)*4);
            opaque_black(row+size_t(x1)*4,size_t(width-x1)*4);
            const auto* input=source.data()+size_t(sy)*stride;
            for(int x=x0;x<x1;++x){std::memcpy(row+size_t(x)*4,input+columns_[x],4);row[size_t(x)*4+3]=255;}
            previous_source_y=sy;
        }
    }
};
}
