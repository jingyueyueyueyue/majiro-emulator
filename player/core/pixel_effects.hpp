#pragma once
#include "pixel_blend.hpp"

namespace majiro::raster {
// Sources are immutable during each row; callers retain the scalar path for
// destination alpha pages and for a source alpha page that aliases the output.
template<bool ExternalMask>
inline void modulated_blit(uint8_t* destination,const uint8_t* source,const uint8_t* mask,
                           size_t pixels,uint32_t color) {
    const unsigned gain[4]={((color)&255u)+1,((color>>8)&255u)+1,
        ((color>>16)&255u)+1,((color>>24)&255u)+1};
    size_t i=0;
#if defined(__ARM_NEON)
    const auto alpha_gain=vdupq_n_u16(uint16_t(gain[0]));
    const uint16x8_t tint[3]={vdupq_n_u16(uint16_t(gain[1])),
        vdupq_n_u16(uint16_t(gain[2])),vdupq_n_u16(uint16_t(gain[3]))};
    for(;i+8<=pixels;i+=8){
        auto s=vld4_u8(source+i*4);
        if constexpr(ExternalMask)s.val[3]=vmvn_u8(vld4_u8(mask+i*4).val[0]);
        const auto opacity=vshrn_n_u16(vmulq_u16(vmovl_u8(s.val[3]),alpha_gain),8);
        const auto dw=vsubq_u16(vdupq_n_u16(256),vmovl_u8(opacity));
        const auto sw=vaddl_u8(opacity,vdup_n_u8(1));
        const auto d=vld4_u8(destination+i*4);
        for(int c=0;c<4;++c){
            if(c<3)s.val[c]=vshrn_n_u16(vmulq_u16(vmovl_u8(s.val[c]),tint[c]),8);
            const auto sum=vmlaq_u16(vmulq_u16(vmovl_u8(d.val[c]),dw),vmovl_u8(s.val[c]),sw);
            s.val[c]=vshrn_n_u16(sum,8);
        }
        vst4_u8(destination+i*4,s);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto tint=_mm_set_epi16(256,short(gain[3]),short(gain[2]),short(gain[1]),
                                 256,short(gain[3]),short(gain[2]),short(gain[1]));
    const auto alpha_gain=_mm_set1_epi16(short(gain[0]));
    const auto zero=_mm_setzero_si128(),max_alpha=_mm_set1_epi32(255);
    for(;i+4<=pixels;i+=4){
        auto s=_mm_loadu_si128(reinterpret_cast<const __m128i*>(source+i*4));
        auto alpha=_mm_srli_epi32(s,24);
        if constexpr(ExternalMask){
            const auto m=_mm_loadu_si128(reinterpret_cast<const __m128i*>(mask+i*4));
            alpha=_mm_andnot_si128(m,max_alpha);
            s=_mm_or_si128(_mm_and_si128(s,_mm_set1_epi32(0x00ffffff)),_mm_slli_epi32(alpha,24));
        }
        const auto opacity=_mm_srli_epi32(_mm_mullo_epi16(alpha,alpha_gain),8);
        const auto pairs=_mm_or_si128(opacity,_mm_slli_epi32(opacity,16));
        s=_mm_packus_epi16(_mm_srli_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(s,zero),tint),8),
                           _mm_srli_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(s,zero),tint),8));
        const auto d=_mm_loadu_si128(reinterpret_cast<const __m128i*>(destination+i*4));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(destination+i*4),
            blend_block(d,s,_mm_unpacklo_epi32(pairs,pairs),_mm_unpackhi_epi32(pairs,pairs)));
    }
#endif
    for(;i<pixels;++i){
        const unsigned alpha=ExternalMask?255u-mask[i*4]:source[i*4+3];
        const unsigned anti=255-(alpha*gain[0]>>8);
        if(anti==255)continue;
        for(int c=0;c<4;++c){
            const unsigned value=c<3?unsigned(source[i*4+c])*gain[c+1]>>8:alpha;
            destination[i*4+c]=anti?uint8_t((unsigned(destination[i*4+c])*(anti+1)+value*(256-anti))>>8):uint8_t(value);
        }
    }
}

inline void interpolate_frames(uint8_t* output,const uint8_t* first,const uint8_t* second,
                               size_t bytes,unsigned anti) {
    size_t i=0;
#if defined(__ARM_NEON)
    const auto a=vdupq_n_u16(uint16_t(anti+1)),b=vdupq_n_u16(uint16_t(256-anti));
    for(;i+16<=bytes;i+=16){
        const auto x=vld1q_u8(first+i),y=vld1q_u8(second+i);
        const auto lo=vmlaq_u16(vmulq_u16(vmovl_u8(vget_low_u8(x)),a),vmovl_u8(vget_low_u8(y)),b);
        const auto hi=vmlaq_u16(vmulq_u16(vmovl_u8(vget_high_u8(x)),a),vmovl_u8(vget_high_u8(y)),b);
        vst1q_u8(output+i,vcombine_u8(vshrn_n_u16(lo,8),vshrn_n_u16(hi,8)));
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto opacity=_mm_set1_epi16(short(255-anti));
    for(;i+16<=bytes;i+=16){
        const auto a=_mm_loadu_si128(reinterpret_cast<const __m128i*>(first+i));
        const auto b=_mm_loadu_si128(reinterpret_cast<const __m128i*>(second+i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output+i),blend_block(a,b,opacity,opacity));
    }
#endif
    for(;i<bytes;++i)output[i]=uint8_t((unsigned(first[i])*(anti+1)+unsigned(second[i])*(256-anti))>>8);
}
}
