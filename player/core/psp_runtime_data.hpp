#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace majiro::psp {
// PSPDATA1: source bytes followed by sorted (group,signed key,offset,length)
// records and original byte strings. The source and strings are never decoded.
class RuntimeData {
    std::vector<uint8_t> bytes_;
    uint32_t base_=0,length_=0,count_=0;
    size_t records_=0,values_=0;
    static void need(bool valid,const char* reason){if(!valid)throw std::runtime_error(reason);}
    uint32_t word(size_t at)const{
        need(at<=bytes_.size()&&bytes_.size()-at>=4,"truncated PSP runtime data");
        return uint32_t(bytes_[at])|uint32_t(bytes_[at+1])<<8|uint32_t(bytes_[at+2])<<16|uint32_t(bytes_[at+3])<<24;
    }
    std::string hex(size_t at,size_t length)const{
        need(at<=bytes_.size()&&length<=bytes_.size()-at,"PSP data slice outside resource");
        constexpr char digits[]="0123456789abcdef";std::string result(length*2,'0');
        for(size_t n=0;n<length;++n){result[n*2]=digits[bytes_[at+n]>>4];result[n*2+1]=digits[bytes_[at+n]&15];}
        return result;
    }
    size_t source_offset(int64_t pointer,size_t length)const{
        need(pointer>=base_&&uint64_t(pointer)-base_<=length_&&length<=length_-(uint64_t(pointer)-base_),
             "PSP source pointer outside original bytes");
        return 24+size_t(pointer-base_);
    }
public:
    explicit RuntimeData(std::vector<uint8_t> bytes):bytes_(std::move(bytes)){
        need(bytes_.size()>=24&&bytes_.size()<=128u*1024*1024&&std::memcmp(bytes_.data(),"PSPDATA1",8)==0,
             "invalid PSP runtime data signature/size");
        base_=word(8);length_=word(12);count_=word(16);
        need(word(20)==0&&length_<=bytes_.size()-24&&count_<1000000,"invalid PSP runtime data header");
        records_=24+length_;values_=records_+uint64_t(count_)*16;
        need(values_<=bytes_.size(),"truncated PSP lookup index");
        uint32_t previous_group=0;int32_t previous_key=0;
        for(uint32_t n=0;n<count_;++n){
            const auto at=records_+size_t(n)*16;
            const auto group=word(at);const auto key=int32_t(word(at+4));
            need(group<3&&(!n||group>previous_group||(group==previous_group&&key>previous_key)),
                 "PSP lookup index must be sorted and unique");
            need(word(at+8)>=values_&&word(at+8)<=bytes_.size()&&word(at+12)<=bytes_.size()-word(at+8),
                 "PSP lookup value outside resource");
            previous_group=group;previous_key=key;
        }
    }
    size_t size()const{return bytes_.size();}
    unsigned byte(int64_t pointer)const{return bytes_[source_offset(pointer,1)];}
    unsigned u16(int64_t pointer)const{const auto at=source_offset(pointer,2);return bytes_[at]|unsigned(bytes_[at+1])<<8;}
    std::string byte_hex(int64_t pointer)const{return hex(source_offset(pointer,1),1);}
    std::string text(int64_t pointer)const{
        const auto at=source_offset(pointer,1);auto end=at;
        while(end<24+length_&&bytes_[end])++end;
        need(end<24+length_,"unterminated PSP source text");return hex(at,end-at);
    }
    std::string chunk(int64_t index)const{
        need(index>=0&&uint64_t(index)*16384<length_,"PSP source chunk outside resource");
        const auto offset=size_t(index)*16384;return hex(24+offset,std::min(size_t(16384),size_t(length_)-offset));
    }
    std::string lookup(uint32_t group,int32_t key)const{
        need(group<3,"unknown PSP lookup group");
        size_t low=0,high=count_;
        while(low<high){const auto middle=low+(high-low)/2,at=records_+middle*16;
            const auto g=word(at);const auto k=int32_t(word(at+4));
            if(g<group||(g==group&&k<key))low=middle+1;else high=middle;
        }
        if(low==count_)return {};
        const auto at=records_+low*16;
        return word(at)==group&&int32_t(word(at+4))==key?hex(word(at+8),word(at+12)):std::string{};
    }
};
}
