// Portable RCT/RC8 decoding. Format reference: GARbro's Majiro ImageRCT/ImageRC8.
// Uses original byte strings for passwords and base names.
#include "majiro_image.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace majiro {
namespace {
void need(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void valid_pixels(const Image& image) {
    const uint64_t pixels=uint64_t(image.width)*image.height;
    need(image.width&&image.height&&image.width<=32768&&image.height<=32768&&
         pixels<=16u*1024*1024&&image.rgba.size()==pixels*4,"invalid image pixel buffer");
}
uint16_t word(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
uint32_t dword(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
constexpr int rgb_shifts[] = {
    -16,-32,-48,-64,-80,-96,49,33,17,1,-15,-31,-47,50,34,18,2,-14,-30,-46,
    51,35,19,3,-13,-29,-45,36,20,4,-12,-28};
constexpr int indexed_shifts[] = {-16,-32,-48,-64,49,33,17,1,-15,-31,-47,34,18,2,-14,-30};
constexpr std::array<uint32_t, 256> make_crc32_table() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t value = i;
        for (int n = 0; n < 8; ++n) value = (value >> 1) ^ ((value & 1) ? 0xEDB88320u : 0);
        table[i] = value;
    }
    return table;
}
constexpr auto kCrc32Table = make_crc32_table();
const std::array<uint8_t, 1024>& key_for(const std::vector<uint8_t>& password) {
    struct KeyCache {
        bool valid = false;
        std::vector<uint8_t> password;
        std::array<uint8_t, 1024> key{};
    };
    thread_local KeyCache cache;
    if (cache.valid && cache.password == password) return cache.key;
    uint32_t crc = 0xFFFFFFFFu;
    for (auto b : password) crc = (crc >> 8) ^ kCrc32Table[(crc ^ b) & 255];
    crc ^= 0xFFFFFFFFu;
    for (unsigned i = 0; i < 256; ++i) {
        const uint32_t value = crc ^ kCrc32Table[(i + crc) & 255];
        cache.key[i * 4 + 0] = uint8_t(value);
        cache.key[i * 4 + 1] = uint8_t(value >> 8);
        cache.key[i * 4 + 2] = uint8_t(value >> 16);
        cache.key[i * 4 + 3] = uint8_t(value >> 24);
    }
    cache.password = password;
    cache.valid = true;
    return cache.key;
}
bool rle_block_copy_enabled() {
    static const bool enabled=[] {
        const char* setting=std::getenv("MAJIRO_IMAGE_RLE_BLOCKS");
        return !setting||std::strcmp(setting,"0")!=0;
    }();
    return enabled;
}
inline void copy_backreference(uint8_t* dst, size_t bytes, size_t distance,
                               size_t remaining_bytes, bool block_copy) {
    const uint8_t* src = dst - distance;
    if (!block_copy) {
        for (size_t i = 0; i < bytes; ++i) dst[i] = src[i];
        return;
    }
    if (distance >= bytes) {
        if (bytes <= 16) {
            if (distance >= 16 && remaining_bytes >= 16) {
                std::memcpy(dst, src, 16);
            } else if (bytes >= 8) {
                std::memcpy(dst, src, 8);
                std::memcpy(dst + bytes - 8, src + bytes - 8, 8);
            } else if (bytes >= 4) {
                std::memcpy(dst, src, 4);
                std::memcpy(dst + bytes - 4, src + bytes - 4, 4);
            } else {
                for (size_t i = 0; i < bytes; ++i) dst[i] = src[i];
            }
        } else {
            std::memcpy(dst, src, bytes);
        }
        return;
    }
    if (distance == 1) {
        std::memset(dst, src[0], bytes);
        return;
    }
    std::memcpy(dst, src, distance);
    size_t copied = distance;
    while (copied < bytes) {
        const size_t block = std::min(copied, bytes - copied);
        std::memcpy(dst + copied, dst, block);
        copied += block;
    }
}
template<int PixelBytes>
std::vector<uint8_t> decompress(std::span<const uint8_t> data, uint32_t w, uint32_t h,
                                bool encrypted) {
    static_assert(PixelBytes == 1 || PixelBytes == 3);
    constexpr unsigned bits = PixelBytes == 3 ? 2 : 3;
    constexpr unsigned mask = (1u << bits) - 1;
    constexpr size_t shift_count = PixelBytes == 3 ? 32 : 16;
    constexpr unsigned shift_mask = PixelBytes == 3 ? 31 : 15;
    constexpr size_t min_count = PixelBytes == 3 ? 1 : 3;

    int64_t dist[shift_count];
    const int64_t width64 = int64_t(w);
    for (size_t i = 0; i < shift_count; ++i) {
        const int shift = PixelBytes == 3 ? rgb_shifts[i] : indexed_shifts[i];
        // Python uses floor shift for negative values; C++ signed shifts
        // are arithmetic in C++20, so the format's displacement agrees.
        dist[i] = (int64_t(shift & 15) * width64 - int64_t(shift >> 4)) * PixelBytes;
    }

    const bool block_copy = rle_block_copy_enabled();
    size_t remaining = size_t(w) * h, pos = 0, cursor = 0, literal = 0;
    std::vector<uint8_t> output(remaining * PixelBytes);
    uint8_t* const out = output.data();
    const uint8_t* const src = data.data();
    const size_t data_size = data.size();
    auto read_word = [&]() {
        need(cursor + 2 <= data_size, "truncated image run length");
        const auto value = word(src + cursor); cursor += 2; return value;
    };
    while (remaining) {
        size_t count = literal + 1;
        const size_t literal_bytes = count * PixelBytes;
        need(count <= remaining && cursor <= data_size
             && literal_bytes <= data_size - cursor, "image literal exceeds bounds");
        if (count == 1) {
            if constexpr (PixelBytes == 1) {
                out[pos] = src[cursor];
            } else {
                out[pos] = src[cursor];
                out[pos + 1] = src[cursor + 1];
                out[pos + 2] = src[cursor + 2];
            }
        } else {
            std::memcpy(out + pos, src + cursor, literal_bytes);
        }
        pos += literal_bytes; cursor += literal_bytes; remaining -= count;
        while (remaining) {
            need(cursor < data_size, "truncated image backreference");
            const auto code = src[cursor++];
            if (!(code & 0x80)) {
                literal = code + (code == 0x7F ? read_word() : 0);
                break;
            }
            const int64_t d = dist[(code >> bits) & shift_mask];
            count = code & mask;
            if (count == mask) count += read_word();
            count += min_count;
            need(count <= remaining && d > 0 && size_t(d) <= pos,
                 "image backreference exceeds bounds");
            const size_t copy_bytes = count * PixelBytes;
            copy_backreference(out + pos, copy_bytes, size_t(d),
                               remaining * PixelBytes, block_copy);
            pos += copy_bytes; remaining -= count;
        }
    }
    need(cursor == data_size || (encrypted && cursor + 2 == data_size
                                 && src[cursor] == 'T' && src[cursor + 1] == 'S'),
         "unconsumed image payload");
    return output;
}
void bgr24_to_rgba32(uint8_t* rgba, const uint8_t* bgr, size_t pixels) {
    size_t i = 0;
#if defined(__ARM_NEON)
    const uint8x16_t opaque = vdupq_n_u8(255);
    for (; i + 16 <= pixels; i += 16) {
        const uint8x16x3_t src = vld3q_u8(bgr + i * 3);
        uint8x16x4_t dst;
        dst.val[0] = src.val[2];
        dst.val[1] = src.val[1];
        dst.val[2] = src.val[0];
        dst.val[3] = opaque;
        vst4q_u8(rgba + i * 4, dst);
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const __m128i mask_r = _mm_set1_epi32(0x00FF0000);
    const __m128i mask_g = _mm_set1_epi32(0x0000FF00);
    const __m128i mask_b = _mm_set1_epi32(0x000000FF);
    const __m128i alpha = _mm_set1_epi32(int(0xFF000000u));
    // Each 16-byte load reads 4 BGR pixels plus 4 lookahead bytes (16 <= 6 * 3).
    for (; i + 6 <= pixels; i += 4) {
        const __m128i raw = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bgr + i * 3));
        const __m128i p01 = _mm_unpacklo_epi32(raw, _mm_srli_si128(raw, 3));
        const __m128i p23 = _mm_unpacklo_epi32(_mm_srli_si128(raw, 6), _mm_srli_si128(raw, 9));
        const __m128i x = _mm_unpacklo_epi64(p01, p23);
        const __m128i r = _mm_srli_epi32(_mm_and_si128(x, mask_r), 16);
        const __m128i g = _mm_and_si128(x, mask_g);
        const __m128i b = _mm_slli_epi32(_mm_and_si128(x, mask_b), 16);
        const __m128i out = _mm_or_si128(_mm_or_si128(r, g), _mm_or_si128(b, alpha));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(rgba + i * 4), out);
    }
#endif
    for (; i < pixels; ++i) {
        rgba[i * 4 + 0] = bgr[i * 3 + 2];
        rgba[i * 4 + 1] = bgr[i * 3 + 1];
        rgba[i * 4 + 2] = bgr[i * 3 + 0];
        rgba[i * 4 + 3] = 255;
    }
}
}

Image read_image(const std::vector<uint8_t>& data, const std::vector<uint8_t>* password) {
    constexpr uint8_t magic[] = {0x98, 0x5A, 0x92, 0x9A};
    need(data.size() >= 20 && std::memcmp(data.data(), magic, 4) == 0, "invalid Majiro image");
    Image image;
    image.width = dword(data.data() + 8); image.height = dword(data.data() + 12);
    const size_t pixels = size_t(image.width) * image.height;
    need(image.width && image.height && image.width <= 32768 && image.height <= 32768
         && pixels <= 16u * 1024 * 1024, "image pixel memory limit exceeded");
    const std::string_view variant(reinterpret_cast<const char*>(data.data() + 4), 4);
    if (variant == "8_00") {
        need(data.size() >= 20 + 768, "truncated RC8 palette");
        std::copy_n(data.begin() + 20, 768, image.palette.begin());
        image.indices = decompress<1>(
            std::span<const uint8_t>(data.data() + 788, data.size() - 788),
            image.width, image.height, false);
        std::array<uint8_t, 1024> lut{};
        for (size_t i = 0; i < 256; ++i) {
            lut[i * 4 + 0] = image.palette[i * 3 + 0];
            lut[i * 4 + 1] = image.palette[i * 3 + 1];
            lut[i * 4 + 2] = image.palette[i * 3 + 2];
            lut[i * 4 + 3] = 255;
        }
        image.rgba.resize(pixels * 4);
        const uint8_t* idx = image.indices.data();
        uint8_t* dst = image.rgba.data();
        for (size_t i = 0; i < pixels; ++i)
            std::memcpy(dst + i * 4, lut.data() + size_t(idx[i]) * 4, 4);
        return image;
    }
    const bool encrypted = variant == "TS00" || variant == "TS01";
    const bool base = variant == "TC01" || variant == "TS01";
    need(encrypted || variant == "TC00" || variant == "TC01", "unsupported RCT image variant");
    size_t offset = 20;
    if (base) {
        need(offset + 2 <= data.size(), "truncated base image name length");
        const uint16_t count = word(data.data() + offset); offset += 2;
        need(count && count <= data.size() - offset && data[offset + count - 1] == 0,
             "invalid base image name");
        image.base_name.assign(reinterpret_cast<const char*>(data.data() + offset), count - 1);
        offset += count;
    }
    const auto length = dword(data.data() + 16);
    need(offset <= data.size() && length == data.size() - offset, "RCT payload length mismatch");
    std::vector<uint8_t> decrypted;
    std::span<const uint8_t> payload(data.data() + offset, length);
    if (encrypted) {
        need(password != nullptr, "encrypted RCT requires image password");
        const auto& key = key_for(*password);
        decrypted.resize(length);
        const uint8_t* src = payload.data();
        uint8_t* dst = decrypted.data();
        size_t i = 0;
        while (i < length) {
            const size_t chunk = std::min<size_t>(1024, length - i);
            for (size_t j = 0; j < chunk; ++j) dst[i + j] = src[i + j] ^ key[j];
            i += chunk;
        }
        payload = decrypted;
    }
    const auto bgr = decompress<3>(payload, image.width, image.height, encrypted);
    image.rgba.resize(pixels * 4);
    bgr24_to_rgba32(image.rgba.data(), bgr.data(), pixels);
    return image;
}

void combine_base(Image& overlay, const Image& base) {
    valid_pixels(overlay);valid_pixels(base);
    need(overlay.width == base.width && overlay.height == base.height, "base image dimensions mismatch");
    const size_t total_bytes = overlay.rgba.size();
    uint8_t* dst = overlay.rgba.data();
    const uint8_t* src = base.rgba.data();
    size_t i = 0;
#if defined(__ARM_NEON)
    const uint32x4_t rgb_mask = vdupq_n_u32(0x00FFFFFFu);
    const uint32x4_t key_color = vdupq_n_u32(0x000000FFu);
    for (; i + 16 <= total_bytes; i += 16) {
        const uint32x4_t ov = vreinterpretq_u32_u8(vld1q_u8(dst + i));
        const uint32x4_t bs = vreinterpretq_u32_u8(vld1q_u8(src + i));
        const uint32x4_t is_key = vceqq_u32(vandq_u32(ov, rgb_mask), key_color);
        vst1q_u8(dst + i, vreinterpretq_u8_u32(vbslq_u32(is_key, bs, ov)));
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const __m128i rgb_mask = _mm_set1_epi32(0x00FFFFFF);
    const __m128i key_color = _mm_set1_epi32(0x000000FF);
    for (; i + 16 <= total_bytes; i += 16) {
        const __m128i ov = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const __m128i bs = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m128i is_key = _mm_cmpeq_epi32(_mm_and_si128(ov, rgb_mask), key_color);
        const __m128i out = _mm_or_si128(_mm_and_si128(is_key, bs), _mm_andnot_si128(is_key, ov));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
#endif
    for (; i < total_bytes; i += 4)
        if (dst[i] == 255 && dst[i + 1] == 0 && dst[i + 2] == 0)
            std::memcpy(dst + i, src + i, 4);
}

void apply_mask(Image& color, const Image& mask) {
    valid_pixels(color);valid_pixels(mask);
    need(color.width == mask.width && color.height == mask.height, "image mask dimensions mismatch");
    const size_t pixels = color.rgba.size() / 4;
    need(mask.indices.empty() || mask.indices.size() == pixels, "invalid image mask indices");
    uint8_t* dst = color.rgba.data();
    // An associated RC8 is a byte transparency plane. Its display
    // palette does not alter the original row blender's mask values.
    if (!mask.indices.empty()) {
        const uint8_t* idx = mask.indices.data();
        size_t i = 0;
#if defined(__ARM_NEON)
        for (; i + 16 <= pixels; i += 16) {
            uint8x16x4_t px = vld4q_u8(dst + i * 4);
            px.val[3] = vmvnq_u8(vld1q_u8(idx + i));
            vst4q_u8(dst + i * 4, px);
        }
#elif defined(__SSE2__) || defined(_M_X64)
        const __m128i rgb_mask = _mm_set1_epi32(0x00FFFFFF);
        const __m128i zero = _mm_setzero_si128();
        const __m128i ff = _mm_set1_epi8(-1);
        for (; i + 4 <= pixels; i += 4) {
            uint32_t m4;
            std::memcpy(&m4, idx + i, 4);
            __m128i m = _mm_xor_si128(_mm_cvtsi32_si128(int(m4)), ff);
            m = _mm_unpacklo_epi8(m, zero);
            m = _mm_unpacklo_epi16(m, zero);
            m = _mm_slli_epi32(m, 24);
            const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i * 4));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4),
                             _mm_or_si128(_mm_and_si128(px, rgb_mask), m));
        }
#endif
        for (; i < pixels; ++i) dst[i * 4 + 3] = uint8_t(255 - idx[i]);
    } else {
        const uint8_t* src = mask.rgba.data();
        for (size_t i = 0; i < pixels; ++i) {
            const size_t off = i * 4;
            const unsigned value = (unsigned(src[off]) + src[off + 1] + src[off + 2]) / 3;
            dst[off + 3] = uint8_t(255 - value);
        }
    }
}

Image transparency_mask(const Image& color) {
    const size_t pixels=size_t(color.width)*color.height;
    need(color.width&&color.height&&pixels<=16u*1024*1024&&color.rgba.size()==pixels*4,
         "invalid PNG transparency source");
    Image mask;mask.width=color.width;mask.height=color.height;
    mask.indices.resize(pixels);mask.rgba.resize(pixels*4);
    for(size_t i=0;i<256;++i)mask.palette[i*3]=mask.palette[i*3+1]=mask.palette[i*3+2]=uint8_t(i);
    for(size_t i=0;i<pixels;++i) {
        const auto value=uint8_t(255-color.rgba[i*4+3]);
        mask.indices[i]=value;
        mask.rgba[i*4]=mask.rgba[i*4+1]=mask.rgba[i*4+2]=value;mask.rgba[i*4+3]=255;
    }
    return mask;
}

std::string inspect_image(const std::vector<uint8_t>& data, const std::vector<uint8_t>* password) {
    try {
        auto image = read_image(data, password);
        std::string pixels;
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < std::min<size_t>(image.rgba.size(), 32); ++i) {
            pixels += hex[image.rgba[i] >> 4]; pixels += hex[image.rgba[i] & 15];
        }
        std::ostringstream out;
        out << "{\"status\":\"passed\",\"width\":" << image.width << ",\"height\":" << image.height
            << ",\"pixel_prefix\":\"" << pixels << "\",\"requires_base\":"
            << (image.base_name.empty() ? "false" : "true") << "}";
        return out.str();
    } catch (const std::exception&) {
        return "{\"status\":\"failed\",\"error\":\"image decode failed\"}";
    }
}
}
