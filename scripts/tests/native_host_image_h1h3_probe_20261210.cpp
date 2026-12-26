#include "image_host_cache.hpp"
#include "media_duration.hpp"
#include "image_resource.hpp"
#include "majiro_image.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void check(bool value,const char* why){if(!value)throw std::runtime_error(why);}
void word(std::vector<uint8_t>& out,uint16_t value){
    out.push_back(uint8_t(value));out.push_back(uint8_t(value>>8));
}
void dword(std::vector<uint8_t>& out,size_t at,uint32_t value){
    for(unsigned i=0;i<4;++i)out[at+i]=uint8_t(value>>(i*8));
}
void duration_contract() {
    auto duration=[](const std::vector<uint8_t>& data) {
        size_t bytes=0;
        return majiro::android_host::archive_duration_ms(uint32_t(data.size()),
            [&](uint32_t at, uint32_t count) {
                bytes+=count;
                check(bytes<=8704 && at<=data.size() && count<=data.size()-at,"media read bounds");
                return std::span<const uint8_t>(data).subspan(at,count);
            });
    };
    std::vector<uint8_t> pcm(44+48000*4);
    std::memcpy(pcm.data(),"RIFF",4);
    dword(pcm,4,uint32_t(pcm.size())-8);
    std::memcpy(pcm.data()+8,"WAVEfmt ",8);
    dword(pcm,16,16);pcm[20]=1;pcm[22]=2;
    dword(pcm,24,48000);dword(pcm,28,48000*4);pcm[32]=4;pcm[34]=16;
    std::memcpy(pcm.data()+36,"data",4);dword(pcm,40,48000*4);
    check(duration(pcm)==1000,"PCM frame count");
    pcm[20]=3;check(!duration(pcm),"non-PCM fallback");pcm[20]=1;
    pcm[32]=2;check(!duration(pcm),"bad PCM stride");pcm[32]=4;
    dword(pcm,40,0xffffffff);check(!duration(pcm),"truncated data");
    dword(pcm,16,0xffffffff);check(!duration(pcm),"truncated format");
    // Synthetic Vorbis identification and end pages with precomputed Ogg CRCs.
    std::vector<uint8_t> ogg(10032);
    std::memcpy(ogg.data(),"OggS\0\2",6);
    ogg[14]=12;dword(ogg,22,0xcc80f65d);ogg[26]=1;ogg[27]=30;
    std::memcpy(ogg.data()+28,"\1vorbis",7);ogg[39]=1;
    dword(ogg,40,44100);ogg[56]=0xb8;ogg[57]=1;
    std::memcpy(ogg.data()+10000,"OggS\0\4",6);
    dword(ogg,10006,66150);ogg[10014]=12;ogg[10018]=2;
    dword(ogg,10022,0x06cab48b);ogg[10026]=1;ogg[10027]=4;
    check(duration(ogg)==1500,"Vorbis granule");
    ogg[10014]=13;check(!duration(ogg),"mixed serial");ogg[10014]=12;
    ogg[10027]=5;check(!duration(ogg),"truncated page");ogg[10027]=4;
    ogg[10031]=7;check(!duration(ogg),"bad page CRC");ogg[10031]=0;
    dword(ogg,10006,0xffffffff);dword(ogg,10010,0xffffffff);dword(ogg,10022,0x401cb52a);
    check(!duration(ogg),"unavailable granule");
    for(size_t length=64;length>0;--length) {
        ogg.resize(length);
        check(!duration(ogg),"short member");
    }
}
constexpr int rgb_shifts[]={
    -16,-32,-48,-64,-80,-96,49,33,17,1,-15,-31,-47,50,34,18,2,-14,-30,-46,
    51,35,19,3,-13,-29,-45,36,20,4,-12,-28};
constexpr int indexed_shifts[]={-16,-32,-48,-64,49,33,17,1,-15,-31,-47,34,18,2,-14,-30};
uint16_t read_word(const std::vector<uint8_t>& data,size_t& cursor){
    check(cursor+2<=data.size(),"reference word bounds");
    const auto value=uint16_t(data[cursor])|uint16_t(data[cursor+1])<<8;cursor+=2;return value;
}
std::vector<uint8_t> reference_unpack(const std::vector<uint8_t>& data,uint32_t w,uint32_t h,
                                      unsigned pixel_bytes){
    size_t remaining=size_t(w)*h,pos=0,cursor=0,literal=0;
    std::vector<uint8_t> output(remaining*pixel_bytes);
    const unsigned bits=pixel_bytes==3?2:3,mask=(1u<<bits)-1;
    while(remaining){
        size_t count=literal+1;
        check(count<=remaining&&cursor<=data.size()&&count*pixel_bytes<=data.size()-cursor,
              "reference literal bounds");
        std::memcpy(output.data()+pos,data.data()+cursor,count*pixel_bytes);
        pos+=count*pixel_bytes;cursor+=count*pixel_bytes;remaining-=count;
        while(remaining){
            check(cursor<data.size(),"reference backreference bounds");
            const auto code=data[cursor++];
            if(!(code&0x80)){
                literal=code+(code==0x7f?read_word(data,cursor):0);break;
            }
            const int shift=pixel_bytes==3?rgb_shifts[(code>>bits)&31]:indexed_shifts[(code>>bits)&15];
            count=code&mask;if(count==mask)count+=read_word(data,cursor);
            count+=pixel_bytes==3?1:3;
            const int64_t displacement=(int64_t(shift>>4)-int64_t(shift&15)*w)*pixel_bytes;
            check(count<=remaining&&displacement<0&&int64_t(pos)+displacement>=0,
                  "reference displacement bounds");
            for(size_t i=0;i<count*pixel_bytes;++i)
                output[pos+i]=output[size_t(int64_t(pos+i)+displacement)];
            pos+=count*pixel_bytes;remaining-=count;
        }
    }
    check(cursor==data.size(),"reference payload consumption");
    return output;
}
std::vector<uint8_t> rc8(uint32_t width,uint32_t height,const std::vector<uint8_t>& payload){
    std::vector<uint8_t> data(788,0);
    const uint8_t magic[]={0x98,0x5a,0x92,0x9a};std::copy_n(magic,4,data.begin());
    std::memcpy(data.data()+4,"8_00",4);
    dword(data,8,width);dword(data,12,height);dword(data,16,uint32_t(payload.size()));
    for(size_t i=0;i<256;++i)for(size_t c=0;c<3;++c)data[20+i*3+c]=uint8_t(i);
    data.insert(data.end(),payload.begin(),payload.end());return data;
}
std::vector<uint8_t> rct(uint32_t width,uint32_t height,const std::vector<uint8_t>& payload){
    std::vector<uint8_t> data(20,0);
    const uint8_t magic[]={0x98,0x5a,0x92,0x9a};std::copy_n(magic,4,data.begin());
    std::memcpy(data.data()+4,"TC00",4);
    dword(data,8,width);dword(data,12,height);dword(data,16,uint32_t(payload.size()));
    data.insert(data.end(),payload.begin(),payload.end());return data;
}
class Rc8Payload {
    uint32_t width,height;
    size_t remaining;
    std::vector<uint8_t> payload;
public:
    Rc8Payload(uint32_t w,uint32_t h,uint8_t initial):width(w),height(h),remaining(size_t(w)*h-1),payload{initial}{}
    void literal(std::initializer_list<uint8_t> bytes){
        const size_t count=bytes.size();check(count>0&&count<=126&&count<=remaining,"literal fixture bounds");
        payload.push_back(uint8_t(count-1));payload.insert(payload.end(),bytes.begin(),bytes.end());remaining-=count;
    }
    void repeat(unsigned shift,size_t count){
        check(shift<16&&count>=3&&count<=65545&&count<=remaining,"repeat fixture bounds");
        size_t code=count-3;uint16_t extra=0;
        if(code>=7){code=7;check(count>=10,"extended repeat fixture");extra=uint16_t(count-10);}
        payload.push_back(uint8_t(0x80|(shift<<3)|code));if((code&7)==7)word(payload,extra);
        remaining-=count;
    }
    std::vector<uint8_t> finish(){check(remaining==0,"incomplete RC8 fixture");return payload;}
};
std::vector<uint8_t> long_rc8(uint32_t width,uint32_t height){
    Rc8Payload payload(width,height,0x5a);
    size_t remaining=size_t(width)*height-1;
    while(remaining){
        const size_t count=std::min<size_t>(65545,remaining);
        payload.repeat(0,count);remaining-=count;
    }
    return rc8(width,height,payload.finish());
}
uint64_t hash_bytes(const majiro::Image& image){
    uint64_t hash=1469598103934665603ull;
    for(const auto* bytes:{&image.indices,&image.rgba})for(uint8_t value:*bytes){
        hash^=value;hash*=1099511628211ull;
    }
    return hash;
}
majiro::Image sample_image(uint8_t value,size_t bytes=16){
    majiro::Image image;image.width=uint32_t(bytes/4);image.height=1;
    image.rgba.assign(bytes,value);return image;
}
uint64_t cache_contract(bool lru){
    majiro::android_host::ImageHostCache cache(lru);
    cache.put("a",sample_image(1));cache.put("b",sample_image(2));cache.put("c",sample_image(3));
    check(cache.find("a")!=nullptr,"cache first hit");
    check(cache.trim("c",32)==1,"cache eviction count");
    check(cache.find("a")&&cache.find("c")&&!cache.find("b"),"LRU eviction order");
    auto retained=cache.find("a");cache.clear();
    check(retained&&retained->rgba==std::vector<uint8_t>(16,1),"shared dependency lifetime");
    check(cache.moved_insertions()==3&&cache.moved_insertion_bytes()==48,"move insertion counters");
    std::string mask;
    check(majiro::page_image_mask("color.rct",true,
        [](const std::string& name){return name=="color_.rc8";},mask)&&mask=="color_.rc8","page mask lookup");
    check(!majiro::page_image_mask("color.rct",false,
        [](const std::string&){return true;},mask),"plain page has no mask");
    return cache.eviction_scan_entries();
}
std::pair<uint64_t,double> cache_benchmark(bool lru){
    majiro::android_host::ImageHostCache cache(lru);
    const auto began=std::chrono::steady_clock::now();
    for(unsigned i=0;i<3000;++i){
        cache.put("image-"+std::to_string(i),sample_image(uint8_t(i)));
        check(cache.trim("",128*16)<=1,"bounded benchmark eviction");
    }
    check(cache.size()==128&&cache.bytes()==128*16,"bounded benchmark size");
    const double ms=std::chrono::duration<double,std::milli>(
        std::chrono::steady_clock::now()-began).count();
    return {cache.eviction_scan_entries(),ms};
}
}

int main(){
    duration_contract();
    unsigned checks=0,rle_cases=0;
    Rc8Payload varied_payload(16,8,10);
    varied_payload.literal({20,30,40});
    varied_payload.repeat(3,8);varied_payload.repeat(0,20);varied_payload.repeat(1,9);
    varied_payload.repeat(2,7);varied_payload.literal({1,2,3,4,5,6,7,8});
    varied_payload.repeat(7,32);varied_payload.repeat(0,40);
    const auto varied=rc8(16,8,varied_payload.finish());
    const auto varied_reference=reference_unpack(std::vector<uint8_t>(varied.begin()+788,varied.end()),16,8,1);
    const auto varied_image=majiro::read_image(varied);
    check(varied_image.indices==varied_reference,"varied RC8 backreferences");++checks;++rle_cases;
    for(size_t i=0;i<varied_reference.size();++i){
        check(varied_image.rgba[i*4]==varied_reference[i]&&varied_image.rgba[i*4+1]==varied_reference[i]&&
              varied_image.rgba[i*4+2]==varied_reference[i]&&varied_image.rgba[i*4+3]==255,
              "RC8 palette conversion");++checks;
    }
    const std::vector<uint8_t> rgb_small_payload={25,50,100,0x82};
    const auto rgb_small=rct(4,1,rgb_small_payload);
    const auto rgb_small_image=majiro::read_image(rgb_small);
    const auto rgb_small_reference=reference_unpack(rgb_small_payload,4,1,3);
    for(size_t i=0;i<4;++i){
        check(rgb_small_image.rgba[i*4]==rgb_small_reference[i*3+2]&&
              rgb_small_image.rgba[i*4+1]==rgb_small_reference[i*3+1]&&
              rgb_small_image.rgba[i*4+2]==rgb_small_reference[i*3], "RGB overlap conversion");++checks;
    }
    ++rle_cases;
    std::vector<uint8_t> rgb_long_payload={3,6,9,0x83};word(rgb_long_payload,65531);
    const auto rgb_long=rct(256,256,rgb_long_payload);
    const auto rgb_long_image=majiro::read_image(rgb_long);
    const auto rgb_long_reference=reference_unpack(rgb_long_payload,256,256,3);
    for(size_t i=0;i<rgb_long_reference.size();i+=3){
        const size_t pixel=i/3;
        check(rgb_long_image.rgba[pixel*4]==rgb_long_reference[i+2]&&
              rgb_long_image.rgba[pixel*4+1]==rgb_long_reference[i+1]&&
              rgb_long_image.rgba[pixel*4+2]==rgb_long_reference[i], "long RGB repeat");++checks;
    }
    ++rle_cases;
    const auto repeated=long_rc8(1024,1024);
    uint64_t hash=0;
    constexpr unsigned iterations=12;
    const auto decode_began=std::chrono::steady_clock::now();
    for(unsigned i=0;i<iterations;++i){
        auto image=majiro::read_image(repeated);hash=hash_bytes(image);
        check(std::all_of(image.indices.begin(),image.indices.end(),[](uint8_t value){return value==0x5a;}),
              "long RC8 repeat");++checks;
    }
    const double decode_ms=std::chrono::duration<double,std::milli>(
        std::chrono::steady_clock::now()-decode_began).count();
    ++rle_cases;
    const auto after_scans=cache_contract(true),before_scans=cache_contract(false);checks+=14;
    const auto after_bench=cache_benchmark(true),before_bench=cache_benchmark(false);
    check(after_bench.first==2872,"LRU constant scan count");++checks;
    check(before_bench.first>after_bench.first*100,"legacy full scan comparison");++checks;
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks
             <<",\"rle_cases\":"<<rle_cases<<",\"rle_iterations\":"<<iterations
             <<",\"rle_pixels_per_iteration\":1048576"
             <<",\"rle_hash\":"<<hash
             <<",\"rle_ms\":"<<decode_ms
             <<",\"lru_contract_scan_after\":"<<after_scans
             <<",\"lru_contract_scan_fallback\":"<<before_scans
             <<",\"lru_benchmark_insertions\":3000"
             <<",\"lru_benchmark_capacity\":128"
             <<",\"lru_benchmark_scan_after\":"<<after_bench.first
             <<",\"lru_benchmark_scan_fallback\":"<<before_bench.first
             <<",\"lru_benchmark_ms_after\":"<<after_bench.second
             <<",\"lru_benchmark_ms_fallback\":"<<before_bench.second
             <<",\"shared_lifetime_verified\":true}\n";
}
