#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace majiro::android_host {
namespace duration_detail {
using Bytes = std::span<const uint8_t>;

inline uint32_t le16(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8;
}
inline uint32_t le32(const uint8_t* p) {
    return le16(p) | le16(p+2) << 16;
}
inline int64_t milliseconds(uint32_t frames, uint32_t rate) {
    return (uint64_t(frames)*1000 + rate/2) / rate;
}

// Accept only ordinary interleaved PCM with one final data chunk. Compressed,
// extensible and unusual RIFF layouts are handled by the platform extractor.
inline std::optional<int64_t> pcm(Bytes head, uint32_t size) {
    if (head.size()<44 || le32(head.data()+4)!=size-8 ||
            std::memcmp(head.data()+8,"WAVE",4)) return {};
    uint32_t rate=0, stride=0;
    for (size_t at=12; at+8<=head.size();) {
        const auto* chunk=head.data()+at;
        const auto n=le32(chunk+4);
        at+=8;
        if (n>size-at) return {};
        if (!std::memcmp(chunk,"fmt ",4)) {
            if (rate || n<16 || n>head.size()-at) return {};
            const auto* format=head.data()+at;
            const auto channels=le16(format+2), bits=le16(format+14);
            rate=le32(format+4);
            stride=le16(format+12);
            if (le16(format)!=1 || channels<1 || channels>8 || bits<8 || bits>32 || bits%8 ||
                    rate<8000 || rate>192000 || stride!=channels*(bits/8) ||
                    le32(format+8)!=rate*stride) return {};
        } else if (!std::memcmp(chunk,"data",4)) {
            if (!stride || !n || n%stride || at+n+(n&1)!=size) return {};
            return milliseconds(n/stride, rate);
        }
        if (n>head.size()-at) return {};
        at+=n+(n&1);
    }
    return {};
}

// A trailing capture pattern can occur inside packet data. Check page framing,
// stream identity and CRC before using its granule as the playback length.
inline bool page_crc(Bytes page) {
    static constexpr auto table=[] {
        std::array<uint32_t,256> result{};
        for (unsigned i=0;i<256;++i) {
            uint32_t v=i<<24;
            for (int b=0;b<8;++b) v=(v<<1)^((v>>31)?0x04c11db7u:0u);
            result[i]=v;
        }
        return result;
    }();
    uint32_t crc=0;
    for (size_t i=0;i<page.size();++i) {
        const auto byte=i>=22&&i<26 ? 0 : page[i];
        crc=(crc<<8)^table[(crc>>24)^byte];
    }
    return crc==le32(page.data()+22);
}
inline std::optional<int64_t> vorbis(Bytes head, Bytes tail) {
    const auto* first=head.data();
    if (head.size()<58 || std::memcmp(first,"OggS\0\2",6) || le32(first+18) ||
            first[26]!=1 || first[27]!=30 || std::memcmp(first+28,"\1vorbis",7) ||
            le32(first+35) || !first[39] || first[57]!=1 || !page_crc(head.first(58))) return {};
    const auto rate=le32(first+40);
    if (rate<8000 || rate>192000) return {};
    for (size_t end=tail.size();end>=28;--end) {
        const auto page=tail.subspan(end-28);
        const auto* p=page.data();
        if (*p!='O' || std::memcmp(p,"OggS\0",5)) continue;
        if ((p[5]&~1)!=4 || le32(p+14)!=le32(first+14) || le32(p+18)<2 ||
                le32(p+10)!=0 || !le32(p+6)) continue;
        const size_t segments=p[26];
        if (!segments || 27+segments>page.size() || p[26+segments]==255) continue;
        size_t length=27+segments;
        for (size_t i=0;i<segments;++i) length+=p[27+i];
        if (length==page.size() && page_crc(page)) return milliseconds(le32(p+6),rate);
    }
    return {};
}
} // namespace duration_detail

// Read only a bounded prefix and suffix of this archive member. A miss (even
// a valid Vorbis page longer than the suffix) keeps the Java duration path.
template<class Read>
std::optional<int64_t> archive_duration_ms(uint32_t size, Read read) {
    if (size<44) return {};
    const auto head=read(0,std::min<uint32_t>(size,512));
    if (head.size()<44) return {};
    if (!std::memcmp(head.data(),"RIFF",4)) return duration_detail::pcm(head,size);
    if (std::memcmp(head.data(),"OggS",4)) return {};
    const auto count=std::min<uint32_t>(size,8192);
    return duration_detail::vorbis(head,read(size-count,count));
}
} // namespace majiro::android_host
