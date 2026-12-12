#include "frame_publication.hpp"
#include "owner_executor.hpp"
#include "portable_pixels.hpp"
#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

using Buffer=std::vector<uint8_t>;
using Clock=std::chrono::steady_clock;
static uint64_t passed_checks=0;
static void check(bool valid,const char* message){if(!valid)throw std::runtime_error(message);++passed_checks;}
static uint64_t hash(const Buffer& bytes){
    uint64_t value=14695981039346656037ull;
    for(auto byte:bytes){value^=byte;value*=1099511628211ull;}return value;
}
static double benchmark(int width,int height,int mode){
    const size_t bytes=size_t(width)*height*4;
    Buffer producer(bytes,73),screen(bytes,73);
    majiro::render::FramePublication pool;
    const int iterations=200;
    // Warm up allocation and the retained/recycled front buffer.
    for(int count=-8;count<iterations;++count){
        producer[0]=uint8_t(count);producer.back()=uint8_t(count>>8);
        const auto began=Clock::now();
        if(mode==0){
            std::function<void()> publish=[pixels=producer,&screen]()mutable{screen=std::move(pixels);};
            publish();
        }else{
            auto frame=mode==1?pool.copy(producer):pool.transfer(producer);
            std::function<void()> publish=[frame,&screen]{std::lock_guard lock(frame->mutex);screen.swap(frame->pixels);};publish();
        }
        const auto ended=Clock::now();
        check(screen.size()==bytes&&screen[0]==uint8_t(count)&&screen.back()==uint8_t(count>>8),"benchmark frame changed");
        if(mode==2&&producer.size()!=bytes)producer.assign(bytes,73);
        if(count>=0){
            static double elapsed[3]{};
            if(count==0)elapsed[mode]=0;
            elapsed[mode]+=std::chrono::duration<double,std::micro>(ended-began).count();
            if(count==iterations-1)return elapsed[mode]/iterations;
        }
    }
    return 0;
}
static void shared_view_checks(){
    using Pool=majiro::render::FramePublication;
    Pool pool;
    std::optional<Pool::Reader> displayed;
    Pool::Lease pending;
    std::weak_ptr<const Buffer> last_view;
    int shared=0;
    majiro::pixels::Host host;
    host.present_shared_view=[&](int w,int h,Buffer& rgba,bool comparable){
        check(w==4&&h==3&&rgba.size()==48,"shared client dimensions");
        check(comparable==(shared!=0),"shared client comparability");
        const auto* original=rgba.data();
        pending=pool.transfer(rgba);
        std::shared_ptr<const Buffer> view(pending,&pending->pixels);
        check(view->data()==original,"shared client copied scratch");
        last_view=view;
        ++shared;
        return view;
    };
    host.present_frame=[&](int,int,const Buffer& rgba,bool){
        displayed.emplace(pool.copy(rgba));return true;
    };
    host.present_owned_frame=[&](int,int,Buffer& rgba,bool){
        displayed.emplace(pool.transfer(rgba));return true;
    };
    majiro::pixels::install(std::move(host));
    auto command=[](const std::string& text){
        const auto result=majiro::pixels::command(text);
        check(result.rfind("OK",0)==0,"shared view command failed");
        return result;
    };
    command("create 1 4 3 0");command("fill 1 0 0 4 3 255");
    command("presentview 1 0 0 0 screen");
    check(pending&&shared==1,"modern bootstrap missing");
    displayed.emplace(std::move(pending));
    const auto red=displayed->pixels();
    check(command("presentview 1 0 0 0 screen")=="OK unchanged"&&shared==1,"duplicate was published");
    command("fill 1 0 0 4 3 65280");command("presentview 1 1 0 0 screen");
    check(shared==2&&pool.owned_frames==2&&pool.copied_bytes==0,"ordinary views require ownership transfer");
    check(displayed->pixels()==red&&pending->pixels[1]==255,"pending fixed view overwrote displayed client");
    // Drop the pending draw and recycle other slots. The unzoomed client
    // still supplies the right-hand border for a later legacy translation.
    pending.reset();
    for(int i=0;i<12;++i){
        command("fill 1 0 0 4 3 "+std::to_string(16711680+i));
        command("present 1 screen");
        check(last_view.use_count()>1&&last_view.lock()->at(1)==255,"retained border slot recycled");
    }
    command("presentview 1 2 1 0 screen");
    check(pool.copied_frames==1,"legacy client did not consume retained bytes");
    for(size_t i=0;i<12;++i){
        const auto& bytes=displayed->pixels();
        const bool border=i%4==3;
        check(bytes[4*i]==(border?0:11)&&bytes[4*i+1]==(border?255:0)&&
              bytes[4*i+2]==(border?0:255)&&bytes[4*i+3]==255,"legacy translated RGBA");
    }
    command("presentview 1 0 1 0 screen");command("presentview 1 2 0 0 screen");
    check(shared==3&&pending&&pool.copied_frames==2,"zero-home legacy view copied the raster");
    const auto legacy=*last_view.lock();
    pending.reset();
    // Recreating pages invalidates the request cache, but the visible
    // client's legacy border still belongs to the preceding screen.
    command("reset_pages");command("create 1 4 3 0");command("fill 1 0 0 4 3 255");
    command("presentview 1 2 1 0 screen");
    auto translated=red;
    for(size_t row=0;row<3;++row){
        const size_t offset=(row*4+3)*4;
        std::copy_n(legacy.data()+offset,4,translated.data()+offset);
    }
    check(displayed->pixels()==translated,"legacy border lost when recreating pages");
    check(majiro::pixels::command("presentview 1 3 0 0 screen").rfind("ERR",0)==0,
          "invalid screen kind bypassed validation");
    command("fill 1 0 0 4 3 16711691");
    command("presentzoom 1 1 0 0 2 screen");
    check(shared==3&&pool.copied_frames==3,"offset or zoom used ordinary path");
    command("presentview 1 0 0 0 screen");pending.reset();
    check(last_view.use_count()==2,"new retained view missing");
    // Regenerate exactly the same client under a new page revision. Rebind
    // the displayed lease while the client snapshot still pins that slot.
    const auto same_image=*last_view.lock();
    auto old_view=last_view;
    command("fill 1 0 0 4 3 16711691");command("presentview 1 0 0 0 screen");
    check(pending&&pending->pixels==same_image,"duplicate raster changed bytes");
    displayed.emplace(std::move(pending));
    check(&displayed->pixels()==last_view.lock().get()&&old_view.use_count()==1,
          "old and new CPU views retained separate displayed slots");
    // Leave a different non-view client on screen during suspension.
    command("fill 1 0 0 4 3 255");command("present 1 screen");
    const auto visible=displayed->pixels();
    const auto retained=*last_view.lock();
    auto staged=pool.copy(red);
    std::weak_ptr<Pool::Frame> idle=pool.copy(red);
    const auto copies=pool.copied_frames,owned=pool.owned_frames;
    pool.trim_idle();
    check(idle.expired()&&staged->pixels==red&&displayed->pixels()==visible,
          "suspension did not isolate idle buffers");
    check(last_view.use_count()==2&&*last_view.lock()==retained,"suspension lost legacy client");
    check(pool.owned_frames==owned&&pool.copied_frames==copies,"suspension reset publication counters");
    command("reset");
    check(last_view.use_count()==1,"reset left a client reference outside the pool");
    pool.trim_idle();
    check(last_view.expired(),"released client remained in a trimmed pool");
    majiro::pixels::install({});
}
int main(){try{
    shared_view_checks();
    majiro::render::FramePublication pool;
    Buffer source(32,7);
    auto address=source.data();auto lease=pool.transfer(source);
    check(lease->pixels.data()==address,"owned publication copied pixels");
    source.assign(32,9);check(lease->pixels[0]==7,"published frame mutated");
    auto copied=pool.copy(source);source[0]=3;check(copied->pixels[0]==9,"retained source aliased");
    lease.reset();copied.reset();
    majiro::OwnerExecutor executor;
    std::vector<uint64_t> seen;
    std::optional<majiro::render::FramePublication::Reader> front;
    executor.run([&]{for(int index=0;index<1000;++index){
        Buffer next(4096,uint8_t(index));auto expected=hash(next);auto frame=pool.transfer(next);
        executor.post([&,frame,expected,index]{
            if(front)check(hash(front->pixels())==seen.back(),"displayed slot recycled early");
            front.emplace(frame);
            check(front->pixels().size()==4096&&hash(front->pixels())==expected,"queued frame corrupted");
            check(seen.size()==size_t(index),"frame reordered");
            seen.push_back(expected);
        });
    }});
    check(seen.size()==1000,"frames dropped");front.reset();
    int retained_count=0,owned_count=0;
    Buffer current;std::string status;
    majiro::pixels::Host host;
    host.load=[](const std::string&,bool){return majiro::Image{};};
    host.present_frame=[&](int,int,const Buffer& rgba,bool comparable){
        ++retained_count;if(comparable&&current==rgba)return false;current=rgba;return true;
    };
    host.present_owned_frame=[&](int,int,Buffer& rgba,bool comparable){
        ++owned_count;if(comparable&&current==rgba)return false;current.swap(rgba);return true;
    };
    host.png=[](const std::string&,int,int,const Buffer&){throw std::runtime_error("unexpected file export");};
    majiro::pixels::install(std::move(host));
    auto command=[&](const std::string& text){auto result=majiro::pixels::command(text);
        check(result.rfind("OK",0)==0,"pixel command failed");return result;};
    command("create 1 4 3 0");command("fill 1 0 0 4 3 197121");
    command("present 1 screen");check(owned_count==1&&current.size()==48,"scratch was not transferred");
    Buffer expected=current;
    check(command("present 1 screen")=="OK unchanged","unchanged publication lost");
    command("fill 1 0 0 1 1 255");command("present 1 screen");
    check(owned_count==2&&current.size()==48&&current[0]==255,"scratch was not rebuilt");
    command("presentview 1 2 0 0 screen");
    check(retained_count==1,"retained view was transferred");
    command("fill 1 0 0 4 3 65280");command("presentview 1 2 1 0 screen");
    check(retained_count==2&&current.size()==48&&current[0]==0&&current[1]==255,"legacy viewport corrupted");
    command("presentzoom 1 0 0 0 2 screen");
    check(current.size()==48&&current[3]==255,"zoom transfer corrupted output");
    command("presentview 1 0 0 0 screen");
    command("fill 1 0 0 4 3 16711680");command("presentview 1 0 0 0 screen");
    check(current[0]==0&&current[1]==0&&current[2]==255,"retained view changed after scratch transfer");
    majiro::pixels::install({});
    std::cout<<"{\"status\":\"passed\",\"queued_frames\":1000,\"functional_checks\":"<<passed_checks<<",\"rows\":[";
    bool first=true;
    for(auto size:std::vector<std::pair<int,int>>{{1280,720},{1920,1080}}){
        std::vector<double> samples[3];
        for(int repeat=0;repeat<9;++repeat)for(int mode=0;mode<3;++mode)samples[mode].push_back(benchmark(size.first,size.second,mode));
        if(!first)std::cout<<',';first=false;
        for(auto& row:samples)std::sort(row.begin(),row.end());
        std::cout<<"{\"width\":"<<size.first<<",\"height\":"<<size.second
          <<",\"frame_bytes\":"<<size_t(size.first)*size.second*4
          <<",\"before_capture_us\":"<<samples[0][4]<<",\"after_reused_copy_us\":"<<samples[1][4]
          <<",\"after_owned_us\":"<<samples[2][4]<<",\"before_copy_bytes\":"<<size_t(size.first)*size.second*4
          <<",\"after_owned_copy_bytes\":0,\"samples_us\":[";
        for(int mode=0;mode<3;++mode){if(mode)std::cout<<',';std::cout<<'[';
            for(size_t at=0;at<samples[mode].size();++at){if(at)std::cout<<',';std::cout<<samples[mode][at];}std::cout<<']';}
        std::cout<<"]}";
    }
    std::cout<<"]}\n";
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
