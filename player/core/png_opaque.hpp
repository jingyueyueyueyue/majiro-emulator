#pragma once
#include "majiro_image.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <zlib.h>

namespace majiro::png_opaque {
namespace detail {
inline uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
inline uint16_t be16(const uint8_t* p) { return uint16_t(p[0])<<8 | p[1]; }
struct Span { const uint8_t* data; size_t size; };
struct Inflate {
    z_stream stream{};
    bool initialized=false, ended=false;
    size_t next=0;
    const std::vector<Span>& input;
    explicit Inflate(const std::vector<Span>& spans):input(spans) {
        initialized=inflateInit(&stream)==Z_OK;
    }
    ~Inflate() { if(initialized)inflateEnd(&stream); }
    bool read(uint8_t* output,size_t size) {
        if(!initialized||ended||size>std::numeric_limits<uInt>::max())return false;
        stream.next_out=output;stream.avail_out=static_cast<uInt>(size);
        while(stream.avail_out) {
            while(!stream.avail_in&&next<input.size()) {
                stream.next_in=const_cast<Bytef*>(input[next].data);
                stream.avail_in=static_cast<uInt>(input[next++].size);
            }
            const auto before_in=stream.avail_in,before_out=stream.avail_out;
            const auto status=inflate(&stream,Z_NO_FLUSH);
            if(status==Z_STREAM_END) { ended=true;return !stream.avail_out; }
            if(status!=Z_OK||(before_in==stream.avail_in&&before_out==stream.avail_out))return false;
        }
        return true;
    }
    bool finish() {
        if(!ended) {
            uint8_t extra=0;
            // A valid stream must end without yielding an additional scanline byte.
            if(read(&extra,1)||!ended||stream.avail_out!=1)return false;
        }
        if(stream.avail_in)return false;
        while(next<input.size())if(input[next++].size)return false;
        return true;
    }
};
inline uint8_t paeth(uint8_t a,uint8_t b,uint8_t c) {
    const int p=int(a)+b-c,pa=std::abs(p-a),pb=std::abs(p-b),pc=std::abs(p-c);
    return pa<=pb&&pa<=pc?a:(pb<=pc?b:c);
}
inline bool unfilter(std::vector<uint8_t>& row,const std::vector<uint8_t>& previous,size_t bpp) {
    const auto filter=row[0];
    // Select once per row; independent Up bytes can then be vectorized.
    if(filter==0)return true;
    if(filter==1)for(size_t i=bpp+1;i<row.size();++i)row[i]=uint8_t(row[i]+row[i-bpp]);
    else if(filter==2)for(size_t i=1;i<row.size();++i)row[i]=uint8_t(row[i]+previous[i]);
    else if(filter==3) {
        for(size_t i=1;i<=bpp&&i<row.size();++i)row[i]=uint8_t(row[i]+previous[i]/2);
        for(size_t i=bpp+1;i<row.size();++i)row[i]=uint8_t(row[i]+((unsigned(row[i-bpp])+previous[i])/2));
    } else if(filter==4) {
        for(size_t i=1;i<=bpp&&i<row.size();++i)row[i]=uint8_t(row[i]+previous[i]);
        for(size_t i=bpp+1;i<row.size();++i)row[i]=uint8_t(row[i]+paeth(row[i-bpp],previous[i],previous[i-bpp]));
    } else return false;
    return true;
}
inline std::optional<Image> decode(const std::vector<uint8_t>& bytes) {
    static constexpr uint8_t signature[]={137,80,78,71,13,10,26,10};
    if(bytes.size()<45||bytes.size()>256u*1024u*1024u||std::memcmp(bytes.data(),signature,8))return {};
    uint32_t width=0,height=0;
    unsigned depth=0,type=0,channels=0;
    bool header=false,palette_seen=false,transparency_seen=false,data_seen=false,end=false;
    std::array<uint8_t,768> palette{};
    std::array<uint8_t,256> alpha;alpha.fill(255);
    size_t palette_count=0;
    std::array<uint16_t,3> transparent{};
    std::vector<Span> idat;
    for(size_t at=8;at<bytes.size();) {
        if(bytes.size()-at<12)return {};
        const auto size=be32(bytes.data()+at);
        if(size>0x7fffffffu||size>bytes.size()-at-12)return {};
        const auto* kind=bytes.data()+at+4;
        const auto* data=kind+4;
        auto crc=crc32(0,kind,4);crc=crc32(crc,data,size);
        if(uint32_t(crc)!=be32(data+size))return {};
        const auto code=be32(kind);
        if(!header&&code!=0x49484452u)return {};
        if(code==0x49484452u) { // IHDR
            if(header||size!=13)return {};
            width=be32(data);height=be32(data+4);depth=data[8];type=data[9];
            if(!width||!height||width>32768||height>32768||uint64_t(width)*height>16u*1024u*1024u||data[10]||data[11]||data[12])return {};
            if(type==0&&(depth==1||depth==2||depth==4||depth==8))channels=1;
            else if(type==3&&(depth==1||depth==2||depth==4||depth==8))channels=1;
            // Matched libpng+bridge measurements justify gray/indexed only.
            // RGB and alpha-channel formats keep the platform decoder.
            else return {};
            header=true;
        } else if(code==0x504c5445u) { // PLTE
            if(data_seen||palette_seen||transparency_seen||type==0||type==4||!size||size>768||size%3)return {};
            palette_count=size/3;
            if(type==3&&palette_count>(1u<<depth))return {};
            std::copy(data,data+size,palette.begin());palette_seen=true;
        } else if(code==0x74524e53u) { // tRNS
            if(data_seen||transparency_seen)return {};
            if(type==3) {
                if(!palette_seen||!size||size>palette_count)return {};
                std::copy(data,data+size,alpha.begin());
            } else if(type==0) {
                if(size!=2)return {};
                transparent[0]=be16(data);
                if(transparent[0]>=(1u<<depth))return {};
            } else if(type==2) {
                if(size!=6)return {};
                for(unsigned c=0;c<3;++c) { transparent[c]=be16(data+c*2);if(transparent[c]>255)return {}; }
            } else return {};
            transparency_seen=true;
        } else if(code==0x49444154u) { // IDAT
            if(type==3&&!palette_seen)return {};
            if(idat.size()>=65536)return {};
            idat.push_back({data,size});data_seen=true;
        } else if(code==0x49454e44u) { // IEND
            if(!data_seen||size||at+12!=bytes.size())return {};
            end=true;break;
        } else {
            // Android can apply color metadata. Preserve its exact behavior by falling back.
            return {};
        }
        at+=size+12;
    }
    if(!end)return {};
    const size_t row_bytes=(size_t(width)*channels*depth+7)/8;
    const size_t bpp=std::max(size_t(1),size_t(channels*depth+7)/8);
    std::vector<uint8_t> row(row_bytes+1),previous(row_bytes+1),rgba_row(size_t(width)*4);
    Inflate inflater(idat);
    Image image;image.width=width;image.height=height;
    for(uint32_t y=0;y<height;++y) {
        if(!inflater.read(row.data(),row.size())||!unfilter(row,previous,bpp))return {};
        const auto* raw=row.data()+1;
        auto* output=image.rgba.empty()?rgba_row.data():image.rgba.data()+size_t(y)*width*4;
        if(type==0||type==3) {
            for(uint32_t x=0;x<width;++x) {
                auto* pixel=output+size_t(x)*4;
                const auto bit=size_t(x)*depth;
                const unsigned value=(raw[bit/8]>>(8-depth-bit%8))&((1u<<depth)-1);
                if(type==3) {
                    if(value>=palette_count||alpha[value]!=255)return {};
                    std::copy_n(palette.data()+value*3,3,pixel);
                } else {
                    if(transparency_seen&&value==transparent[0])return {};
                    pixel[0]=pixel[1]=pixel[2]=uint8_t(value*255/((1u<<depth)-1));
                }
                pixel[3]=255;
            }
        } else if(type==2) {
            for(uint32_t x=0;x<width;++x) {
                auto* pixel=output+size_t(x)*4;
                const auto* source=raw+size_t(x)*3;
                if(transparency_seen&&source[0]==transparent[0]&&source[1]==transparent[1]&&source[2]==transparent[2])return {};
                std::copy_n(source,3,pixel);
                pixel[3]=255;
            }
        } else if(type==4) {
            for(uint32_t x=0;x<width;++x) {
                auto* pixel=output+size_t(x)*4;
                const auto* source=raw+size_t(x)*2;
                if(source[1]!=255)return {};
                pixel[0]=pixel[1]=pixel[2]=source[0];
                pixel[3]=255;
            }
        } else {
            for(uint32_t x=0;x<width;++x)if(raw[size_t(x)*4+3]!=255)return {};
            std::memcpy(output,raw,size_t(width)*4);
        }
        // Delay the full frame allocation until an opaque scanline is known.
        if(image.rgba.empty()) {
            image.rgba.resize(size_t(width)*height*4);
            std::memcpy(image.rgba.data(),rgba_row.data(),rgba_row.size());
        }
        row.swap(previous);
    }
    if(!inflater.finish())return {};
    return image;
}
} // namespace detail

// BitmapFactory/getPixels performs premultiply/unpremultiply for transparent
// pixels. Only fully opaque, profile-free gray/indexed PNGs bypass it.
inline std::optional<Image> decode(const std::vector<uint8_t>& bytes) {
    try { return detail::decode(bytes); }
    catch(const std::bad_alloc&) { return {}; }
    catch(const std::length_error&) { return {}; }
}
} // namespace majiro::png_opaque
