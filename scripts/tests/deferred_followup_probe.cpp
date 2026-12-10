#include "portable_pixels.cpp"
#include <chrono>
#include <iostream>
using namespace majiro::pixels;
using namespace majiro::render;
static std::vector<uint8_t> visible;
static bool capture=true;
static std::set<uint64_t> uploaded,static_uploaded;
static uint64_t uploaded_bytes=0,static_bytes=0,gpu_frames=0;
static std::string call(const std::string& text){
    const auto result=command(text);if(result.rfind("OK",0)!=0)throw std::runtime_error(text+": "+result);return result;
}
static std::string sprite(int page,int angle=0){return std::to_string(page)+" 0 0 128 72 32 20 1 1 "+std::to_string(angle)+" 20 0";}
static std::string batch(std::initializer_list<std::string> commands){std::string text="batch\n";
    for(const auto& command:commands)text+=std::to_string(command.size())+"\n"+command;return text;}
static void setup(bool gpu,int width=256,int height=144){
    display_lists(false);call("reset");
    for(int page=1;page<=4;++page){call("create "+std::to_string(page)+" "+std::to_string(width)+" "+std::to_string(height)+" 1");
        call("fill "+std::to_string(page)+" 0 0 "+std::to_string(width)+" "+std::to_string(height)+" "+std::to_string(0xff000000u|page*0x123456u));}
    display_lists(gpu);
}
static std::vector<uint8_t> frame(const std::vector<std::string>& requests,bool gpu){
    setup(gpu);for(const auto& request:requests)call(request);return visible;
}
int main(){try{
    Host host;
    host.present_frame=[](int,int,const std::vector<uint8_t>& bytes,bool){if(capture)visible=bytes;return true;};
    host.display_list=[](const DisplayList& list){++gpu_frames;
        for(const auto& draw:list.draws)for(const auto* texture:{&draw.texture,&draw.mask})if(texture->rgba){
            if(uploaded.insert(texture->identity).second)uploaded_bytes+=texture->rgba->size();
            // Pages 2/3 use these exact constant colors in this workload.
            const auto& bytes=*texture->rgba;
            if(bytes.size()>4&&((bytes[0]==0xacu&&bytes[1]==0x68u)||(bytes[0]==0x02u&&bytes[1]==0x9du))&&
               static_uploaded.insert(texture->identity).second)static_bytes+=bytes.size();
        }
        if(capture)visible=materialize(list);return true;};
    install(host);uint64_t mismatch=0;
    setup(true);const auto a="present 1 screen\n"+sprite(2,15),b="present 1 screen\n"+sprite(3);
    for(int n=0;n<1000;++n){call("set 2 0 0 "+std::to_string(n));call(a);const auto expected=visible;call(b);call(a);if(visible!=expected)++mismatch;}
    uint64_t exact=0,total=0;
    const std::vector<std::vector<std::string>> cases={
        {"fill 1 5 6 80 60 102030","present 1 screen"},
        {"fill 1 -20 -20 60 50 112233","present 1 screen"},
        {"paste 1 2 0 0 128 72 25 35 0.75 -1 0 45 0","present 1 screen"},
        {"presentview 1 0 12 -7 screen\n"+sprite(2)},
        {"presentview 1 1 -13 8 screen\n"+sprite(2)},
        {"presentview 1 2 0 0 screen","presentview 1 2 5 -3 screen"},
        {"alpha 2 7 1","fill 7 0 0 10 10 100","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"extfill 4 0 0 5 5 123 80","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"release 2","create 2 256 144 1","fill 2 0 0 256 144 34","present 1 screen\n"+sprite(2)},
        {"checkpoint_begin","fill 2 0 0 256 144 99","present 1 screen\n"+sprite(2),"checkpoint_rollback","present 1 screen\n"+sprite(2)},
        {"copy 2 0 0 100 60 1 10 10","copy 1 0 0 100 60 3 10 10","copy 2 0 0 100 60 1 30 30","present 3 screen"},
        {"fill 1 0 0 256 144 122","copy 2 0 0 100 60 1 0 0","copy 1 0 0 100 60 3 10 10","copy 3 0 0 100 60 1 30 30","present 1 screen"},
        {"present 1 screen\n"+sprite(2),"extfill 2 3 2 30 30 0 0","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"swap 2 0 0 80 60 3 4 5","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"modify 3 0 0 80 60 2 5 5 80 60 15 1 1","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"glyph9 2 3 4 0 10 10 12345 128 1","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"textrun 3 4 2 1 0 0 1\n00000000000000","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"drawmode 2 1","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"alpha 2 7 1","fill 7 0 0 30 30 200","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"thumbnail 3 2","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"thumbrect 3 0 0 80 60 2 10 10 40 30","present 1 screen\n"+sprite(2)},
        {"present 1 screen\n"+sprite(2),"smoothframe 3 0 0 0 0 256 144 2 128","present 1 screen\n"+sprite(2)},
        {"alpha 2 7 1","fill 7 0 0 256 144 200","present 1 screen\n"+sprite(2),
            batch({"release 2","create 2 256 144 1","fill 2 0 0 256 144 12345","alpha 2 7 0"}),"present 1 screen\n"+sprite(2)},
    };
    for(const auto& requests:cases){const auto expected=frame(requests,false);const auto actual=frame(requests,true);++total;if(actual==expected)++exact;}
    capture=false;setup(true,1280,720);benchmark_materializations=0;
    for(int n=0;n<200;++n){call("fill 1 0 0 1280 720 0");call("fill 1 10 10 32 16 123");
        call("paste 1 2 0 0 128 72 30 30 1 1 0 0 0");call("present 1 screen\n"+sprite(2));}
    const auto ui_materializations=benchmark_materializations;
    setup(true,1280,720);uploaded.clear();static_uploaded.clear();uploaded_bytes=static_bytes=0;gpu_frames=0;benchmark_materializations=0;
    const auto began=std::chrono::steady_clock::now();
    for(int n=0;n<200;++n){
        call("fill 1 0 0 1280 720 "+std::to_string(n));
        call("fill 1 10 10 32 16 "+std::to_string(n+100));
        call("paste 1 2 0 0 128 72 30 30 1 1 0 0 0");
        call("extfill 4 1 1 5 5 123 80");
        call("present 1 screen\n"+sprite(2)+"\n"+sprite(3));
    }
    const auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-began).count()/200;
    std::cout<<"{\"mixed_frames\":1000,\"mixed_mismatches\":"<<mismatch<<",\"exact_cases\":"<<exact<<",\"total_cases\":"<<total
        <<",\"workload_frames\":200,\"producer_us_per_frame\":"<<us<<",\"new_texture_ids\":"<<uploaded.size()
        <<",\"source_bytes\":"<<uploaded_bytes<<",\"static_texture_ids\":"<<static_uploaded.size()<<",\"static_source_bytes\":"<<static_bytes
        <<",\"materializations\":"<<benchmark_materializations<<",\"ui_materializations\":"<<ui_materializations<<"}";
    return 0;
}catch(const std::exception& error){std::cerr<<error.what();return 1;}}
