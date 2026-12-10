#include "gles3_integer_display.hpp"
#include "portable_pixels.hpp"
#include <EGL/egl.h>
#include <iostream>
#include <random>
#include <chrono>
#include <sstream>
#include <stdexcept>

using namespace majiro::render;
static IntegerDisplay display;
static uint64_t checks=0;
static void check(bool ok,const std::string& message){++checks;if(!ok)throw std::runtime_error(message);}
static std::vector<uint8_t> opaque(std::vector<uint8_t> bytes){for(size_t n=3;n<bytes.size();n+=4)bytes[n]=255;return bytes;}
static std::vector<uint8_t> cpu_frame;
static DisplayList gpu_list;
static uint64_t gpu_submissions=0,cpu_submissions=0;
static bool last_gpu=false,capture_cpu=true;
static void command(const std::string& text){const auto result=majiro::pixels::command(text);check(result.rfind("OK",0)==0,text+": "+result);}
static std::string row(int page,int sx,int sy,int w,int h,double x,double y,double xs,double ys,int mode,int anti,int center){
    std::ostringstream out;out.precision(17);out<<page<<' '<<sx<<' '<<sy<<' '<<w<<' '<<h<<' '<<x<<' '<<y<<' '<<xs<<' '<<ys<<' '<<mode<<' '<<anti<<' '<<center;return out.str();
}
static void compare_frames(const std::function<void()>& render,const std::string& label,bool expected_gpu){
    majiro::pixels::display_lists(false);command("reset");render();
    const auto expected=cpu_frame;
    majiro::pixels::display_lists(true);command("reset");render();
    const bool submitted=last_gpu;check(submitted==expected_gpu,"GPU fallback selection");
    if(submitted){std::string error;check(display.render(gpu_list,error),error);std::vector<uint8_t> actual;check(display.read(actual,error),error);
        actual=opaque(std::move(actual));check(materialize(gpu_list)==actual,"deferred border materialization differs from integer shader");if(actual!=expected){size_t at=0;while(at<actual.size()&&actual[at]==expected[at])++at;
            throw std::runtime_error("GPU pixel mismatch byte "+std::to_string(at)+" expected "+std::to_string(expected[at])+" actual "+std::to_string(actual[at])+" in "+label);}
    }else check(cpu_frame==expected,"CPU replay bytes differ");
}
static void compare(const std::vector<std::string>& requests,bool expected_gpu=true){
    compare_frames([&]{for(const auto& request:requests)command(request);},requests.back(),expected_gpu);
}
static void draw_raster(bool glyph){
    if(glyph){
        const majiro::pixels::GlyphPlacement placements[]={{0,-4,3},{0,10,5}};
        majiro::pixels::glyph9_batch(4,2,3,placements,std::size(placements),0xabc123,197,1);
    }else{
        constexpr std::array<majiro::pixels::TriangleVertex,9> ring{{
            {17,11,18},{15,15,50},{11,17,30},{7,15,45},{5,11,70},
            {7,7,30},{11,5,18},{15,7,60},{17,11,18}
        }};
        majiro::pixels::fill_triangle_fan(4,1,{11,11,255},ring,0xabcdef);
    }
}
int main(){try{
    EGLDisplay egl=eglGetDisplay(EGL_DEFAULT_DISPLAY);EGLint major=0,minor=0;
    check(eglInitialize(egl,&major,&minor),"initialize ANGLE EGL");eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint config_attributes[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig config{};EGLint count=0;check(eglChooseConfig(egl,config_attributes,&config,1,&count)&&count==1,"choose EGL ES3 config");
    const EGLint context_attributes[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};const auto context=eglCreateContext(egl,config,EGL_NO_CONTEXT,context_attributes);
    const EGLint surface_attributes[]={EGL_WIDTH,128,EGL_HEIGHT,128,EGL_NONE};auto surface=eglCreatePbufferSurface(egl,config,surface_attributes);
    check(context!=EGL_NO_CONTEXT&&surface!=EGL_NO_SURFACE&&eglMakeCurrent(egl,surface,surface,context),"make ES3 context current");
    std::string error;check(display.initialize(error),error);
    {
        IntegerDisplay composed;
        auto pixels=std::make_shared<std::vector<uint8_t>>(960*544*4);
        for(size_t at=0;at<pixels->size();++at)(*pixels)[at]=uint8_t(at*73);
        Draw copy;
        copy.kind=Draw::copy;
        copy.texture={1,960,544,pixels,Texture::UploadOrigin::cpu_barrier};
        unit_rectangle(copy,960,544,0,0,960,544,0,0);
        DisplayList frame{960,544,0,1,{copy}};
        std::vector<uint8_t> actual;
        check(composed.render(frame,error)&&composed.read(actual,error)&&actual==*pixels,
              "full CPU frame keeps exact RGBA");
        check(composed.render(frame,error)&&composed.uploads==1&&composed.draws==0&&
              composed.blits==0&&composed.bytes()==0,"composed frame reuses the framebuffer");
        check(composed.render({960,544,0,2,{}},error),"clear after composed frame");
        check(composed.render(frame,error)&&composed.read(actual,error)&&actual==*pixels&&
              composed.uploads==2,"clear invalidates the last upload");
        composed.invalidate();
        check(composed.render(frame,error)&&composed.read(actual,error)&&actual==*pixels&&
              composed.uploads==3,"device invalidation rebuilds the composed framebuffer");
        composed.clear();
    }
    std::mt19937 random(0x4d4a4f);std::map<std::string,majiro::Image> images;
    for(int n=0;n<6;++n){majiro::Image image;image.width=37;image.height=29;image.rgba.resize(37*29*4);
        for(auto& value:image.rgba)value=uint8_t(random());image.indices.resize(37*29);for(size_t p=0;p<image.indices.size();++p)image.indices[p]=image.rgba[p*4];images[std::to_string(n)]=std::move(image);}
    majiro::pixels::Host host;host.load=[&](const std::string& name,bool){return images.at(name);};
    host.present_frame=[](int,int,const std::vector<uint8_t>& bytes,bool){if(capture_cpu)cpu_frame=bytes;last_gpu=false;++cpu_submissions;return true;};
    host.present=[](int,int,std::vector<uint8_t> bytes){if(capture_cpu)cpu_frame=std::move(bytes);last_gpu=false;++cpu_submissions;};
    host.display_list=[](const DisplayList& list){gpu_list=list;last_gpu=true;++gpu_submissions;return true;};majiro::pixels::install(std::move(host));
    const std::vector<std::string> setup={"load 1 1 0","load 2 1 1","load 3 1 2","load 4 1 3","load8 5 1 4","load8 6 1 5"};
    uint64_t exact_frames=0,fallback_frames=0;
    for(int n=0;n<360;++n){auto requests=setup;requests.push_back("fill 1 0 0 37 29 "+std::to_string(random()));
        const int mode=n%5,anti=(n/5)%7==0?254:int(random()%255);requests.push_back("drawmode 2 "+std::to_string(mode));
        if(n%3==0)requests.push_back("antidata 2 5");
        double xs=(n%2?-1.0:1.0)*(n%4==0?1.0:n%4==1?0.73:n%4==2?1.000000119:2.15);
        double ys=n%5==0?-0.83:n%5==1?1.0:1.31;
        const std::string sprite=row(2,-2+n%3,-1+n%2,29,21,-3+n%33,2+n%20,xs,ys,0,anti,n%2);
        requests.push_back("present 1 screen\n"+sprite);compare(requests);++exact_frames;
    }
    for(int n=0;n<160;++n){auto requests=setup;requests.push_back("fill 1 0 0 37 29 "+std::to_string(random()));
        // Metadata precedes fill so the destination remains deferred.
        if(n%2==0){requests.insert(requests.end()-1,"antidata 2 5");}
        const std::string operation=n%3==0?"copy 2 -2 -1 35 27 1 -3 2":n%3==1?
            "extcopy 2 0 0 35 27 1 -2 2 "+std::to_string(n%255)+(n%2?" 4 1":" 4 0"):
            "blitmod 1 2 -2 1 35 27 "+std::to_string(random());
        requests.push_back(operation);requests.push_back("present 1 screen");compare(requests);++exact_frames;
    }
    // GPU source pages without a deferred fill and multiple scaled sprites.
    for(int n=0;n<30;++n){auto requests=setup;requests.push_back("presentview 1 0 0 0 screen\n"+row(2,0,0,37,29,3,1,0.7,0.9,0,n,0)+"\n"+row(3,0,0,37,29,30,25,-1.3,-1.1,0,n*3,1));compare(requests);++exact_frames;}
    for(int n=0;n<20;++n){auto requests=setup;requests.push_back("fill 1 0 0 37 29 23");requests.push_back("present 1 screen\n"+row(2,0,0,37,29,10,10,1,1,15,0,0));compare(requests,false);++fallback_frames;}
    for(int n=0;n<4;++n){auto requests=setup;requests.push_back("present 1 screen\n"+row(2,0,0,37,29,10,10,1.3,0.7,n%2?360:-360,0,0));compare(requests,false);++fallback_frames;}
    // Cached nine-pass glyphs with independent alpha and every edge clipped.
    for(int n=0;n<64;++n){auto requests=setup;if(n%2)requests.push_back("antidata 2 6");requests.push_back("fill 1 0 0 37 29 255");
        requests.push_back("glyph9 1 2 3 0 "+std::to_string(n%41-3)+" "+std::to_string(n%31-3)+" "+std::to_string(random())+" "+std::to_string(n*4)+" 1");
        requests.push_back("present 1 screen");compare(requests);++exact_frames;}
    majiro::Image atlas;atlas.width=70;atlas.height=69;
    atlas.rgba.resize(atlas.width*atlas.height*4);atlas.indices.resize(atlas.width*atlas.height);
    for(auto& value:atlas.rgba)value=uint8_t(random());
    for(auto& value:atlas.indices)value=uint8_t(random());
    images["atlas"]=std::move(atlas);
    const std::string glyph_2x="glyph9 1 7 8 65 -4 -3 16448192 223 2";
    const std::string second_glyph_2x="glyph9 1 7 8 64 13 10 16777215 240 2";
    const std::string glyph_1x="glyph9 1 7 8 65 22 15 14079702 191 1";
    auto atlas_requests=setup;
    for(const auto* request:{"load 7 1 atlas","load 8 1 atlas","load8 9 1 atlas","antidata 7 9","antidata 8 9",
                             "fill 1 0 0 37 29 255"})atlas_requests.emplace_back(request);
    for(const auto& request:{glyph_2x,second_glyph_2x,glyph_1x,std::string("present 1 screen")})atlas_requests.push_back(request);
    compare(atlas_requests);++exact_frames;
    size_t glyph_draws=0;
    for(const auto& draw:gpu_list.draws){
        if(draw.kind!=Draw::glyph_foreground&&draw.kind!=Draw::glyph_outline)continue;
        const int size=glyph_draws<18?32:16;
        for(const auto& texture:{draw.texture,draw.mask}){
            check(texture.width==size&&texture.height==size&&texture.rgba&&texture.rgba->size()==size_t(size*size*4),
                  "glyph snapshot must contain exactly one cell");
        }
        ++glyph_draws;
    }
    check(glyph_draws==27,"clipped glyphs must retain all nine passes");
    for(const auto& request:{std::string("fill 9 32 32 32 32 0"),std::string("fill 1 0 0 37 29 255"),glyph_2x,
                             std::string("present 1 screen")})atlas_requests.push_back(request);
    compare(atlas_requests);++exact_frames;
    {
        majiro::Image hd_atlas;
        hd_atlas.width=2048;hd_atlas.height=4096;
        hd_atlas.rgba.resize(size_t(hd_atlas.width)*hd_atlas.height*4);
        for(size_t at=0;at<hd_atlas.rgba.size();at+=4){
            hd_atlas.rgba[at]=24;hd_atlas.rgba[at+1]=24;hd_atlas.rgba[at+2]=28;
            hd_atlas.rgba[at+3]=uint8_t(at/4^(at/4/hd_atlas.width));
        }
        images.emplace("hd_atlas",std::move(hd_atlas));
        compare({"load 2 1 hd_atlas","load 3 1 hd_atlas","create 4 37 29 0","create 7 37 29 0",
                 "fill 4 0 0 37 29 112233","glyph9 4 2 3 0 -3 2 16777215 255 2",
                 "glyph9 4 2 3 1 13 9 16777215 255 2","copy 4 0 0 37 29 7 0 0",
                 "release 2","release 3","present 7 screen"});
        check(gpu_list.draws.size()==1&&gpu_list.draws.front().kind==Draw::glyph_batch&&
              gpu_list.draws.front().glyphs->positions.size()==2,
              "first scalar HD glyph starts a packed batch that survives a full copy");
        images.erase("hd_atlas");
        ++exact_frames;
    }
    for(bool glyph:{false,true}){
        compare_frames([&]{
            for(const auto& request:setup)command(request);
            command("fill 1 0 0 37 29 137");
            command("copy 3 0 0 19 17 1 3 4");
            command("copy 3 0 0 18 18 2 3 4");
            command("fill 4 0 0 37 29 129");
            draw_raster(glyph);
            command("present 1 screen");
        },"raster preserves unrelated deferred copy",true);
        check(gpu_list.clear==137,"raster materialized an unrelated page");
        ++exact_frames;
        compare_frames([&]{
            for(const auto& request:setup)command(request);
            command("copy 3 0 0 18 18 2 3 4");
            command("fill 4 0 0 37 29 129");
            draw_raster(glyph);
            command("present 4 screen");
        },"raster reads deferred destination and atlas",true);
        ++exact_frames;
        compare_frames([&]{
            for(const auto& request:setup)command(request);
            command("alpha 4 7 1");
            command("antidata 2 7");
            command("blitmod 1 2 1 2 32 24 4294967295");
            draw_raster(glyph);
            command("get 1 0 0");
            command("present 1 screen");
        },"deferred replay preserves a reader of the raster destination mask",true);
        ++exact_frames;
    }
    const auto read_copied_page=[&](bool gpu){
        majiro::pixels::display_lists(gpu);
        command("reset");
        for(const auto& request:setup)command(request);
        command("fill 1 0 0 37 29 144855");
        command("blitmod 1 4 2 4 28 20 2543548587");
        command("copy 1 0 0 37 29 2 0 0");
        command("create 10 37 29 0");
        command("copy 2 0 0 37 29 10 0 0");
        command("release 2");
        command("release 4");
        command("fill 1 0 0 37 29 0");
        command("fill 10 0 0 1 1 18972");
        command("extfill 10 -4 -3 25 22 4390258 113");
        command("extfill 10 11 7 20 28 35190 254");
        command("extfill 10 0 0 37 29 4294967295 255");
        return majiro::pixels::rgba_texture(10,37,29);
    };
    const auto raw_copy=read_copied_page(false);
    check(std::any_of(raw_copy.begin(),raw_copy.end(),[](uint32_t pixel){return pixel>>24!=255;}),
          "raw copy test needs nonopaque alpha");
    check(read_copied_page(true)==raw_copy,"raw copy after release and partial overwrite differs");
    {
        auto requests=setup;
        requests.emplace_back("fill 1 0 0 37 29 144855");
        requests.emplace_back("copy 1 0 0 37 29 2 0 0");
        requests.emplace_back("extfill 2 -4 -3 25 22 4390258 113");
        requests.emplace_back("extfill 2 11 7 20 28 35190 254");
        requests.emplace_back("present 2 screen");
        compare(requests);++exact_frames;
        check(gpu_list.draws.size()==2,"translucent fills should stay in the GPU list");
    }
    for(const auto* replacement:{"copy 10 1 1 37 29 11 -1 -1","extcopy 10 1 1 37 29 11 -1 -1 0"}){
        auto requests=setup;
        requests.emplace_back("load 10 0 1");
        requests.emplace_back("create 11 35 27 0");
        requests.emplace_back("fill 11 0 0 35 27 305419896");
        requests.emplace_back("copy 3 0 0 10 10 11 0 0");
        requests.emplace_back(replacement);
        requests.emplace_back("present 11 screen");
        compare(requests);++exact_frames;
        check(gpu_list.draws.size()==1,"full overwrite kept obsolete destination draws");
        requests.insert(requests.end()-1,"get 11 0 0");
        compare(requests);++exact_frames;
    }
    for(int n=0;n<20;++n){auto requests=setup;requests.push_back("presentview 1 2 0 0 screen\n"+row(2,0,0,37,29,3,1,0.7,0.9,0,n,0));
        requests.push_back("fill 1 0 0 37 29 33");requests.push_back("presentview 1 2 "+std::to_string(n-10)+" "+std::to_string(n-11)+" screen");
        compare(requests,false);++fallback_frames;}
    command("reset");for(const auto& request:setup)command(request);
    check(majiro::pixels::command("presentview 1 99 0 0 screen").rfind("ERR",0)==0,"invalid screen profile accepted");
    check(majiro::pixels::command("present 1 screen\n2 0 0 37 29 0 0 1e39 1 0 0 0").rfind("ERR",0)==0,"invalid scale accepted");
    // An unchanged source must not upload again on the second client frame.
    std::string renderer=reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    auto bytes=std::make_shared<std::vector<uint8_t>>(128*128*4,128);Draw draw;draw.texture={999999,128,128,bytes};draw.source_alpha=true;
    unit_rectangle(draw,128,128,0,0,128,128,0,0);DisplayList retained{128,128,255,1,{draw}};
    check(display.render(retained,error),error);const auto upload_before=display.uploaded_bytes;
    for(int n=0;n<20;++n)check(display.render(retained,error),error);
    check(display.uploaded_bytes==upload_before,"retained source reuploaded");
    const auto steady_upload=display.uploaded_bytes-upload_before;
    // Validate the actual normalized device pass and shared movie orientation.
    const std::vector<uint8_t> corners{255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};
    check(display.scene_frame(2,2,corners,error),error);check(display.present(128,128,true,error),error);
    auto device_pixel=[&](int x,int y){std::array<uint8_t,4> pixel{};glReadPixels(x,y,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());return pixel;};
    check(device_pixel(31,96)==std::array<uint8_t,4>{255,0,0,255},"integer screen top-left orientation");
    check(device_pixel(96,31)==std::array<uint8_t,4>{255,255,255,255},"integer screen bottom-right orientation");
    GLuint video=0;glGenTextures(1,&video);glBindTexture(GL_TEXTURE_2D,video);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,corners.data());
    check(display.overlay(video,2,2,0,0,2,2,128,128,2,2,error),error);
    check(device_pixel(31,96)==std::array<uint8_t,4>{0,0,255,255},"shared video matches old readback vertical flip");
    check(device_pixel(96,31)==std::array<uint8_t,4>{0,255,0,255},"shared video bottom-right orientation");
    check(display.present(128,128,false,error),error);check(device_pixel(64,64)==std::array<uint8_t,4>{0,0,0,255},"movie clearBackground black");
    glDeleteTextures(1,&video);
    std::ostringstream measurements;bool first=true;capture_cpu=false;
    for(const auto dimensions:{std::array<int,2>{1280,720},std::array<int,2>{1920,1080}}){
        const int width=dimensions[0],height=dimensions[1];majiro::Image image;image.width=width;image.height=height;image.rgba.resize(size_t(width)*height*4);
        for(auto& value:image.rgba)value=uint8_t(random());images["7"]=image;images["8"]=std::move(image);
        std::vector<double> times[2];uint64_t warm_uploaded=0,after_uploaded=0;
        for(int gpu=0;gpu<2;++gpu){majiro::pixels::display_lists(gpu!=0);command("reset");command("load 1 1 7");command("load 2 1 8");
            auto frame=[&](int index){command("present 1 screen\n"+row(2,0,0,width,height,13,19,0.83,1.17,0,index%100+1,0));if(gpu){check(display.render(gpu_list,error),error);glFinish();}};
            for(int n=0;n<5;++n)frame(n);if(gpu)warm_uploaded=display.uploaded_bytes;
            for(int batch=0;batch<7;++batch){const auto start=std::chrono::steady_clock::now();for(int n=0;n<10;++n)frame(batch*10+n+20);
                times[gpu].push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/10);}
            if(gpu)after_uploaded=display.uploaded_bytes;std::sort(times[gpu].begin(),times[gpu].end());
        }
        if(!first)measurements<<',';first=false;measurements<<"{\"width\":"<<width<<",\"height\":"<<height<<",\"cpu_us\":"<<times[0][3]<<",\"gpu_us\":"<<times[1][3]
            <<",\"steady_source_upload_bytes\":"<<after_uploaded-warm_uploaded<<"}";
    }
    display.abandon();check(!display.initialized()&&display.bytes()==0&&display.width()==0,"lost context names retained");
    check(display.initialize(error)&&display.render(retained,error),error);std::vector<uint8_t> recovered;
    check(display.read(recovered,error),error);check(opaque(recovered)==materialize(retained),"integer recovery pixels differ");
    std::cout<<"{\"status\":\"passed\",\"assertions\":"<<checks<<",\"exact_frames\":"<<exact_frames<<",\"fallback_frames\":"<<fallback_frames
             <<",\"renderer\":\""<<renderer<<"\",\"steady_frames\":20,\"steady_uploaded_bytes\":"<<steady_upload<<",\"benchmarks\":["<<measurements.str()<<"]}";
    display.clear();eglMakeCurrent(egl,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(egl,surface);eglDestroyContext(egl,context);eglTerminate(egl);return 0;
}catch(const std::exception& error){std::cerr<<error.what();return 1;}}


