#include "screen_present.hpp"
#include "screen_view.hpp"
#include "portable_pixels.hpp"
#include <chrono>
#include <iostream>
#include <random>
#include <string>

using Buffer=std::vector<uint8_t>;
using Clock=std::chrono::steady_clock;
static uint64_t checks=0;
static void check(bool valid,const char* message){if(!valid)throw std::runtime_error(message);++checks;}
static void scalar_zoom(Buffer& result,const Buffer& source,int width,int height,int zoom){
    result.resize(source.size());
    const int left=(width-zoom)/2,top=(height-zoom)/2;
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const size_t to=(size_t(y)*width+x)*4;
        if(x<left||y<top||x>=left+zoom||y>=top+zoom)result[to]=result[to+1]=result[to+2]=0;
        else{
            const int sx=int(int64_t(x-left)*width/zoom),sy=int(int64_t(y-top)*height/zoom);
            const size_t from=(size_t(sy)*width+sx)*4;
            std::memcpy(result.data()+to,source.data()+from,4);
        }
        result[to+3]=255;
    }
}
static void scalar_copy(uint8_t* output,const uint8_t* input,size_t bytes){
    for(size_t at=0;at<bytes;at+=4){std::memcpy(output+at,input+at,4);output[at+3]=255;}
}
static uint64_t hash(const Buffer& bytes){uint64_t value=14695981039346656037ull;
    for(auto byte:bytes){value^=byte;value*=1099511628211ull;}return value;}
static double median(std::vector<double> samples){std::sort(samples.begin(),samples.end());return samples[samples.size()/2];}
static void retained_view_checks(){
    using majiro::screen::Frame;
    using majiro::screen::Kind;
    constexpr int w=5,h=3;
    Buffer previous(w*h*4),next(w*h*4);
    for(size_t i=0;i<previous.size();++i){
        previous[i]=uint8_t(i*13+33);
        next[i]=uint8_t(i*17+7);
    }
    struct View { Kind kind; int x,y; bool reads_border; };
    const View views[]={
        {Kind::modern,2,-1,false},{Kind::fixed,-1,1,false},{Kind::modern,-17,0,false},
        {Kind::legacy,0,0,false},{Kind::legacy,w,-2*h,false},
        {Kind::legacy,1,0,true},{Kind::legacy,-1,2,true},{Kind::legacy,0,-1,true}
    };
    for(const auto& view:views)for(bool resized:{false,true}){
        // Swapping the dimensions preserves byte count but invalidates all borders.
        const int old_w=resized?h:w,old_h=resized?w:h;
        Frame eager,deferred,shared;
        auto prior=previous;
        eager.compose(prior,old_w,old_h,0,0,Kind::modern);
        int restores=0;
        deferred.defer(old_w,old_h,[&]{++restores;return previous;});
        const auto lease=std::make_shared<const Buffer>(previous);
        shared.retain(old_w,old_h,lease);
        auto a=next,b=next,c=next;
        const auto& expected=eager.compose(a,w,h,view.x,view.y,view.kind);
        check(deferred.compose(b,w,h,view.x,view.y,view.kind)==expected,"deferred border RGBA");
        check(shared.compose(c,w,h,view.x,view.y,view.kind)==expected,"shared border RGBA");
        check(restores==int(view.reads_border&&!resized),"redundant or missing legacy restoration");
        check(lease.use_count()==1&&*lease==previous,"immutable client retained or overwritten");
    }
    Frame mixed;
    int restores=0;
    mixed.defer(w,h,[&]{++restores;return next;});
    const auto lease=std::make_shared<const Buffer>(previous);
    mixed.retain(w,h,lease);
    auto input=next;
    check(mixed.compose(input,w,h,1,0,Kind::legacy)[16]==previous[16]&&restores==0,
          "CPU client did not supersede pending GPU client");
    mixed.retain(w,h,lease);
    mixed.defer(w,h,[&]{++restores;return next;});
    check(lease.use_count()==1&&mixed.compose(input,w,h,1,0,Kind::legacy)[16]==next[16]&&restores==1,
          "GPU client did not supersede retained CPU client");
}
int main(){try{
    retained_view_checks();
    std::mt19937 random(73129);majiro::screen::ZoomFrame zoomer;
    for(int test=0;test<2400;++test){
        const int width=1+int(random()%85),height=1+int(random()%81),zoom=1+int(random()%180);
        Buffer source(size_t(width)*height*4),expected,actual;
        for(auto& byte:source)byte=uint8_t(random());
        scalar_zoom(expected,source,width,height,zoom);
        zoomer.compose(actual,source,width,height,zoom);
        check(expected==actual,"random zoom mismatch");
        scalar_copy(expected.data(),source.data(),source.size());
        majiro::screen::copy_opaque(actual.data(),source.data(),source.size());
        check(expected==actual,"opaque copy mismatch");
        actual=source;majiro::screen::copy_opaque(actual.data(),actual.data(),actual.size());
        check(expected==actual,"inplace opaque mismatch");
    }
    // Exercise production dispatch through home/crop/zoom using an independent
    // scalar view and pixel oracle. All source RGBA bytes, including alpha, vary.
    for(int profile=0;profile<3;++profile){
        const int width=17,height=13;
        Buffer input(size_t(width)*height*4),frame;
        for(auto& byte:input)byte=uint8_t(random());
        majiro::pixels::Host host;
        host.load=[&](const std::string&,bool){majiro::Image image;image.width=width;image.height=height;image.rgba=input;return image;};
        host.present_frame=[&](int,int,const Buffer& rgba,bool comparable){if(comparable&&frame==rgba)return false;frame=rgba;return true;};
        majiro::pixels::install(std::move(host));
        auto command=[&](const std::string& value){const auto reply=majiro::pixels::command(value);check(reply.rfind("OK",0)==0,"production command failed");};
        command("load 1 1 fixture");
        majiro::screen::Frame viewport;
        for(auto home:std::vector<std::pair<int,int>>{{0,0},{1,3},{-4,-2},{23,-17},{0,0}}){
            for(int zoom:std::vector<int>{1,2,12,17,18,31,32768}){
                Buffer source=input;for(size_t at=3;at<source.size();at+=4)source[at]=255;
                const auto& view=viewport.compose(source,width,height,home.first,home.second,static_cast<majiro::screen::Kind>(profile));
                Buffer expected;scalar_zoom(expected,view,width,height,zoom);
                command("presentzoom 1 "+std::to_string(profile)+" "+std::to_string(home.first)+" "+std::to_string(home.second)+" "+std::to_string(zoom)+" screen");
                check(frame==expected,"production zoom frame mismatch");
            }
        }
        majiro::pixels::install({});
    }
    std::cout<<"{\"status\":\"passed\",\"functional_checks\":"<<checks<<",\"rows\":[";
    bool first=true;
    for(auto dimensions:std::vector<std::pair<int,int>>{{1280,720},{1920,1080}}){
        const int width=dimensions.first,height=dimensions.second;
        Buffer source(size_t(width)*height*4),before,after;
        for(auto& byte:source)byte=uint8_t(random());
        for(int zoom:std::vector<int>{width/2,width,width*2}){
            std::vector<double> times[2];majiro::screen::ZoomFrame cached;
            for(int trial=0;trial<11;++trial)for(int mode=0;mode<2;++mode){
                source[0]=uint8_t(trial);
                const auto began=Clock::now();
                if(mode)cached.compose(after,source,width,height,zoom);else scalar_zoom(before,source,width,height,zoom);
                const auto elapsed=std::chrono::duration<double,std::micro>(Clock::now()-began).count();
                if(trial>1)times[mode].push_back(elapsed);
                if(mode)check(before==after,"timed zoom mismatch");
            }
            if(!first)std::cout<<',';first=false;
            std::cout<<"{\"width\":"<<width<<",\"height\":"<<height<<",\"zoom\":"<<zoom
                <<",\"before_us\":"<<median(times[0])<<",\"after_us\":"<<median(times[1])
                <<",\"rgba_fnv1a64\":\""<<hash(after)<<"\"}";
        }
    }
    std::cout<<"],\"opaque_rows\":[";first=true;
    for(auto dimensions:std::vector<std::pair<int,int>>{{1280,720},{1920,1080}}){
        const int width=dimensions.first,height=dimensions.second;
        Buffer source(size_t(width)*height*4),before(source.size()),after(source.size());
        for(auto& byte:source)byte=uint8_t(random());
        for(bool inplace:{false,true}){
            std::vector<double> times[2];
            for(int trial=0;trial<31;++trial)for(int mode=0;mode<2;++mode){
                auto& result=mode?after:before;
                if(inplace)result=source;
                const auto* input=inplace?result.data():source.data();
                const auto began=Clock::now();
                if(mode)majiro::screen::copy_opaque(result.data(),input,result.size());
                else scalar_copy(result.data(),input,result.size());
                const auto elapsed=std::chrono::duration<double,std::micro>(Clock::now()-began).count();
                if(trial>1)times[mode].push_back(elapsed);
                if(mode)check(before==after,"timed opaque mismatch");
            }
            if(!first)std::cout<<',';first=false;
            std::cout<<"{\"width\":"<<width<<",\"height\":"<<height<<",\"inplace\":"<<(inplace?"true":"false")
                <<",\"before_us\":"<<median(times[0])<<",\"after_us\":"<<median(times[1])<<'}';
        }
    }
    std::cout<<"]}\n";
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
