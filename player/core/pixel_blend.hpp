#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace majiro::raster {

// The Majiro channel weights sum to 257. The maximum numerator is 65535,
// so unsigned 16-bit lanes reproduce the scalar result without saturation.
inline uint8_t channel(uint8_t dst, uint8_t src, unsigned opacity) {
    return uint8_t((dst * (256 - opacity) + src * (1 + opacity)) >> 8);
}

#if defined(__SSE2__) || defined(_M_X64)
inline __m128i blend_words(__m128i dst, __m128i src, __m128i opacity) {
    // Equivalent modulo 65536 to dst*(256-opacity) + src*(1+opacity).
    const auto base = _mm_add_epi16(_mm_slli_epi16(dst, 8), src);
    const auto delta = _mm_mullo_epi16(_mm_sub_epi16(src, dst), opacity);
    return _mm_srli_epi16(_mm_add_epi16(base, delta), 8);
}

inline __m128i blend_block(__m128i dst, __m128i src, __m128i lo, __m128i hi) {
    const auto zero = _mm_setzero_si128();
    return _mm_packus_epi16(
        blend_words(_mm_unpacklo_epi8(dst, zero), _mm_unpacklo_epi8(src, zero), lo),
        blend_words(_mm_unpackhi_epi8(dst, zero), _mm_unpackhi_epi8(src, zero), hi));
}
#endif

inline void blend_constant(uint8_t* dst, const uint8_t* src, size_t bytes, unsigned anti) {
    size_t i = 0;
#if defined(__ARM_NEON)
    const auto dw = vdup_n_u8(uint8_t(anti + 1));
    const auto sw = vdup_n_u8(uint8_t(256 - anti)); // caller guarantees 1..254
    for (; i + 16 <= bytes; i += 16) {
        const auto d = vld1q_u8(dst + i);
        const auto s = vld1q_u8(src + i);
        const auto lo = vmlal_u8(vmull_u8(vget_low_u8(d), dw), vget_low_u8(s), sw);
        const auto hi = vmlal_u8(vmull_u8(vget_high_u8(d), dw), vget_high_u8(s), sw);
        vst1q_u8(dst + i, vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8)));
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto opacity = _mm_set1_epi16(short(255 - anti));
    for (; i + 16 <= bytes; i += 16) {
        const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), blend_block(d, s, opacity, opacity));
    }
#endif
    for (; i < bytes; ++i) dst[i] = channel(dst[i], src[i], 255 - anti);
}

template<bool ExternalMask>
inline void blend_masked(uint8_t* dst, const uint8_t* src, const uint8_t* mask,
                         size_t pixels, unsigned anti) {
    size_t i = 0;
#if defined(__ARM_NEON) && defined(__aarch64__)
    const auto anti8 = vdup_n_u8(uint8_t(anti));
    for (; i + 8 <= pixels; i += 8) {
        auto s = vld4_u8(src + i * 4);
        if constexpr (ExternalMask) s.val[3] = vmvn_u8(vld4_u8(mask + i * 4).val[0]);
        auto opacity = vqsub_u8(s.val[3], anti8);
        if (anti) opacity = vbic_u8(opacity, vceq_u8(opacity, vdup_n_u8(1)));
        if (vmaxv_u8(opacity) == 0) continue;
        if (vminv_u8(opacity) != 255) {
            const auto sw = vaddl_u8(opacity, vdup_n_u8(1));
            const auto dw = vsubq_u16(vdupq_n_u16(256), vmovl_u8(opacity));
            const auto d = vld4_u8(dst + i * 4);
            for (int c = 0; c < 4; ++c) {
                const auto sum = vmlaq_u16(vmulq_u16(vmovl_u8(d.val[c]), dw),
                                           vmovl_u8(s.val[c]), sw);
                s.val[c] = vshrn_n_u16(sum, 8);
            }
        }
        vst4_u8(dst + i * 4, s);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto anti8 = _mm_set1_epi8(char(anti));
    const auto max_alpha = _mm_set1_epi32(255);
    for (; i + 4 <= pixels; i += 4) {
        auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i * 4));
        auto alpha = _mm_srli_epi32(s, 24);
        if constexpr (ExternalMask) {
            const auto m = _mm_loadu_si128(reinterpret_cast<const __m128i*>(mask + i * 4));
            alpha = _mm_andnot_si128(m, max_alpha);
            s = _mm_or_si128(_mm_and_si128(s, _mm_set1_epi32(0x00ffffff)), _mm_slli_epi32(alpha, 24));
        }
        auto opacity = _mm_subs_epu8(alpha, anti8);
        if (anti) opacity = _mm_andnot_si128(_mm_cmpeq_epi32(opacity, _mm_set1_epi32(1)), opacity);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(opacity, _mm_setzero_si128())) == 0xffff) continue;
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(opacity, max_alpha)) != 0xffff) {
            const auto pairs = _mm_or_si128(opacity, _mm_slli_epi32(opacity, 16));
            const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i * 4));
            s = blend_block(d, s, _mm_unpacklo_epi32(pairs, pairs), _mm_unpackhi_epi32(pairs, pairs));
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), s);
    }
#endif
    for (; i < pixels; ++i) {
        const auto* color = src + i * 4;
        auto* out = dst + i * 4;
        const unsigned alpha = ExternalMask ? 255u - mask[i * 4] : color[3];
        if (alpha <= anti + (anti != 0)) continue;
        const unsigned opacity = alpha - anti;
        for (int c = 0; c < 3; ++c) out[c] = channel(out[c], color[c], opacity);
        out[3] = channel(out[3], uint8_t(alpha), opacity);
    }
}

// Dedicated 4-channel masked extcopy kernel: reads reverse-alpha from mask[i*4]
// but blends all 4 source channels including raw src[i*4+3] without overwriting
// src[3] with (255 - mask[i*4]).
inline void blend_extcopy_masked_4ch(uint8_t* dst, const uint8_t* src, const uint8_t* mask,
                                     size_t pixels, unsigned anti) {
    size_t i = 0;
#if defined(__ARM_NEON) && defined(__aarch64__)
    const auto anti8 = vdup_n_u8(uint8_t(anti));
    for (; i + 8 <= pixels; i += 8) {
        const auto alpha = vmvn_u8(vld4_u8(mask + i * 4).val[0]);
        auto opacity = vqsub_u8(alpha, anti8);
        if (anti) opacity = vbic_u8(opacity, vceq_u8(opacity, vdup_n_u8(1)));
        if (vmaxv_u8(opacity) == 0) continue;
        auto s = vld4_u8(src + i * 4);
        if (vminv_u8(opacity) != 255) {
            const auto sw = vaddl_u8(opacity, vdup_n_u8(1));
            const auto dw = vsubq_u16(vdupq_n_u16(256), vmovl_u8(opacity));
            const auto d = vld4_u8(dst + i * 4);
            for (int c = 0; c < 4; ++c) {
                const auto sum = vmlaq_u16(vmulq_u16(vmovl_u8(d.val[c]), dw),
                                           vmovl_u8(s.val[c]), sw);
                s.val[c] = vshrn_n_u16(sum, 8);
            }
        }
        vst4_u8(dst + i * 4, s);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto anti8 = _mm_set1_epi8(char(anti));
    const auto max_alpha = _mm_set1_epi32(255);
    const auto zero = _mm_setzero_si128();
    const auto one = _mm_set1_epi32(1);
    for (; i + 4 <= pixels; i += 4) {
        const auto m = _mm_loadu_si128(reinterpret_cast<const __m128i*>(mask + i * 4));
        const auto alpha = _mm_andnot_si128(m, max_alpha);
        auto opacity = _mm_subs_epu8(alpha, anti8);
        if (anti) opacity = _mm_andnot_si128(_mm_cmpeq_epi32(opacity, one), opacity);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(opacity, zero)) == 0xffff) continue;
        auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i * 4));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(opacity, max_alpha)) != 0xffff) {
            const auto pairs = _mm_or_si128(opacity, _mm_slli_epi32(opacity, 16));
            const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i * 4));
            s = blend_block(d, s, _mm_unpacklo_epi32(pairs, pairs), _mm_unpackhi_epi32(pairs, pairs));
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), s);
    }
#endif
    for (; i < pixels; ++i) {
        const unsigned alpha = 255u - mask[i * 4];
        if (alpha <= anti + (anti != 0)) continue;
        const unsigned opacity = alpha - anti;
        auto* out = dst + i * 4;
        const auto* color = src + i * 4;
        for (int c = 0; c < 4; ++c) out[c] = channel(out[c], color[c], opacity);
    }
}

inline void blend_table(uint8_t* dst, const uint8_t* src, const uint8_t* mask,
                        size_t pixels, const uint8_t* table) {
    size_t i = 0;
#if defined(__ARM_NEON) && defined(__aarch64__)
    for (; i + 8 <= pixels; i += 8) {
        const uint8_t a0 = table[mask[(i + 0) * 4]];
        const uint8_t a1 = table[mask[(i + 1) * 4]];
        const uint8_t a2 = table[mask[(i + 2) * 4]];
        const uint8_t a3 = table[mask[(i + 3) * 4]];
        const uint8_t a4 = table[mask[(i + 4) * 4]];
        const uint8_t a5 = table[mask[(i + 5) * 4]];
        const uint8_t a6 = table[mask[(i + 6) * 4]];
        const uint8_t a7 = table[mask[(i + 7) * 4]];
        if ((a0 & a1 & a2 & a3 & a4 & a5 & a6 & a7) == 255u) continue;
        if ((a0 | a1 | a2 | a3 | a4 | a5 | a6 | a7) == 0u) {
            std::memcpy(dst + i * 4, src + i * 4, 32);
            continue;
        }
        const uint8_t anti_arr[8] = {a0, a1, a2, a3, a4, a5, a6, a7};
        const auto anti = vld1_u8(anti_arr);
        const auto dw = vaddl_u8(anti, vdup_n_u8(1));
        const auto sw = vsubq_u16(vdupq_n_u16(256), vmovl_u8(anti));
        const auto d = vld4_u8(dst + i * 4);
        const auto s = vld4_u8(src + i * 4);
        uint8x8x4_t out;
        for (int c = 0; c < 4; ++c) {
            const auto sum = vmlaq_u16(vmulq_u16(vmovl_u8(d.val[c]), dw),
                                       vmovl_u8(s.val[c]), sw);
            out.val[c] = vshrn_n_u16(sum, 8);
        }
        vst4_u8(dst + i * 4, out);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    for (; i + 4 <= pixels; i += 4) {
        const unsigned a0 = table[mask[(i + 0) * 4]];
        const unsigned a1 = table[mask[(i + 1) * 4]];
        const unsigned a2 = table[mask[(i + 2) * 4]];
        const unsigned a3 = table[mask[(i + 3) * 4]];
        if ((a0 & a1 & a2 & a3) == 255u) continue;
        const auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i * 4));
        if ((a0 | a1 | a2 | a3) == 0u) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), s);
            continue;
        }
        const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i * 4));
        const short o0 = short(255 - a0), o1 = short(255 - a1);
        const short o2 = short(255 - a2), o3 = short(255 - a3);
        const auto lo = _mm_set_epi16(o1, o1, o1, o1, o0, o0, o0, o0);
        const auto hi = _mm_set_epi16(o3, o3, o3, o3, o2, o2, o2, o2);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), blend_block(d, s, lo, hi));
    }
#endif
    for (; i < pixels; ++i) {
        const unsigned anti = table[mask[i * 4]];
        if (anti == 255) continue;
        auto* out = dst + i * 4;
        const auto* color = src + i * 4;
        if (anti == 0) std::memcpy(out, color, 4);
        else for (int c = 0; c < 4; ++c) out[c] = channel(out[c], color[c], 255 - anti);
    }
}

template<bool ExternalMask>
inline void interpolate_mask_rgb(uint8_t* dst, const uint8_t* first, const uint8_t* second,
                                 size_t pixels, unsigned anti) {
    size_t i = 0;
#if defined(__ARM_NEON)
    const auto aw = vdupq_n_u16(uint16_t(anti + 1));
    const auto bw = vdupq_n_u16(uint16_t(256 - anti));
    for (; i + 8 <= pixels; i += 8) {
        const auto f = vld4_u8(first + i * 4);
        const auto s = vld4_u8(second + i * 4);
        auto d = vld4_u8(dst + i * 4);
        const auto a = ExternalMask ? f.val[0] : vmvn_u8(f.val[3]);
        const auto b = ExternalMask ? s.val[0] : vmvn_u8(s.val[3]);
        const auto sum = vmlaq_u16(vmulq_u16(vmovl_u8(a), aw), vmovl_u8(b), bw);
        const auto value = vshrn_n_u16(sum, 8);
        d.val[0] = d.val[1] = d.val[2] = value;
        vst4_u8(dst + i * 4, d);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const auto opacity = _mm_set1_epi16(short(255 - anti));
    const auto low_byte = _mm_set1_epi32(255);
    const auto alpha_keep = _mm_set1_epi32(int(0xff000000u));
    for (; i + 4 <= pixels; i += 4) {
        const auto f = _mm_loadu_si128(reinterpret_cast<const __m128i*>(first + i * 4));
        const auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(second + i * 4));
        const auto a = ExternalMask ? _mm_and_si128(f, low_byte) : _mm_andnot_si128(_mm_srli_epi32(f, 24), low_byte);
        const auto b = ExternalMask ? _mm_and_si128(s, low_byte) : _mm_andnot_si128(_mm_srli_epi32(s, 24), low_byte);
        const auto v = blend_words(a, b, opacity);
        const auto rgb = _mm_or_si128(_mm_or_si128(v, _mm_slli_epi32(v, 8)), _mm_slli_epi32(v, 16));
        const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i * 4));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4),
                         _mm_or_si128(rgb, _mm_and_si128(d, alpha_keep)));
    }
#endif
    for (; i < pixels; ++i) {
        const unsigned a = ExternalMask ? first[i * 4] : 255u - first[i * 4 + 3];
        const unsigned b = ExternalMask ? second[i * 4] : 255u - second[i * 4 + 3];
        const auto value = uint8_t((a * (anti + 1) + b * (256 - anti)) >> 8);
        auto* out = dst + i * 4;
        out[0] = out[1] = out[2] = value;
    }
}

} // namespace majiro::raster
