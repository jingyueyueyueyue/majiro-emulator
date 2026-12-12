#include "portable_pixels.cpp"
#include "gles3_integer_display.hpp"
#include <EGL/egl.h>
#include <chrono>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>

using namespace majiro::pixels;
using namespace majiro::render;
static IntegerDisplay display;
static DisplayList submitted;
static std::vector<uint8_t> presented_cpu;
static uint64_t checks=0,scaled_cases=0;
static std::map<std::string,majiro::Image> images;
static void check(bool ok,const std::string& message){++checks;if(!ok)throw std::runtime_error(message);}
static std::vector<uint8_t> opaque(std::vector<uint8_t> bytes){for(size_t n=3;n<bytes.size();n+=4)bytes[n]=255;return bytes;}
static void call(const std::string& text){const auto result=majiro::pixels::command(text);check(result.rfind("OK",0)==0,text+": "+result);}
static std::string modify(int sw,int sh,int sx,int sy,int width,int height,int dx,int dy,int dw,int dh,double xs,double ys){
    std::ostringstream out;out.precision(17);out<<"modify 1 "<<sx<<' '<<sy<<' '<<width<<' '<<height<<" 2 "<<dx<<' '<<dy<<' '<<dw<<' '<<dh<<" 0 "<<xs<<' '<<ys;return out.str();
}
static void install_image(const std::string& name,int width,int height,std::mt19937& random,bool indexed=false){
    majiro::Image image;image.width=width;image.height=height;image.rgba.resize(size_t(width)*height*4);
    for(auto& value:image.rgba)value=uint8_t(random());
    if(indexed){image.indices.resize(size_t(width)*height);for(size_t n=0;n<image.indices.size();++n)image.indices[n]=image.rgba[n*4];}
    images[name]=std::move(image);
}
struct Result { uint64_t baseline_materializations=0,current_materializations=0,pending=0,scaled_draws=0; };
static Result compare(const std::vector<std::string>& setup,const std::string& request,bool unrelated){
    const auto prepare=[&](bool gpu,bool optimized){
        display_lists(false);call("reset");display_lists(gpu);
        gpu_precision_barrier(optimized);gpu_scaled_modify(optimized);gpu_deferred_forward(optimized);
        if(unrelated){call("create 3 19 17 0");call("create 4 19 17 0");}
        for(const auto& item:setup)call(item);
        if(unrelated){call("fill 3 0 0 19 17 137");call("fill 4 0 0 19 17 289");}
    };
    presented_cpu.clear();prepare(false,false);call(request);call("presentview 2 0 0 0 screen");
    const auto expected=presented_cpu,raw=get(2).rgba;check(!expected.empty(),"CPU reference frame missing");
    prepare(true,false);gpu_materializations=0;gpu_scaled_modify_draws=0;call(request);
    const auto baseline_materializations=gpu_materializations;gpu_materialize(2);
    check(get(2).rgba==raw,"disabled-path raw destination differs from the CPU provider");
    prepare(true,true);gpu_materializations=0;gpu_scaled_modify_draws=0;call(request);
    Result result{baseline_materializations,gpu_materializations,gpu_pages.size(),gpu_scaled_modify_draws};
    call("presentview 2 0 0 0 screen");
    std::string error;check(display.render(submitted,error),error);std::vector<uint8_t> actual;
    check(display.read(actual,error),error);check(opaque(actual)==expected,"GPU and CPU provider frame bytes differ");
    gpu_materialize(2);check(get(2).rgba==raw,"GPU and CPU provider raw destination bytes differ");
    return result;
}
static size_t cache_checks(){
    std::string error;constexpr int width=1024,height=576;
    auto bytes=std::make_shared<std::vector<uint8_t>>(8*8*4);for(size_t n=0;n<bytes->size();++n)(*bytes)[n]=uint8_t(n*37);
    Draw draw;draw.texture={0xabcdef,8,8,bytes};draw.source_alpha=true;draw.left=draw.top=0;draw.right=width;draw.bottom=height;
    check(sample_axis(draw.samples_x,width,8,0,8,32,.83,true),"x cache fixture");
    check(sample_axis(draw.samples_y,height,8,0,8,32,1.17,true),"y cache fixture");
    DisplayList list{width,height,0,1,{draw}};
    check(display.render(list,error),error);const auto uploads=display.sample_uploads,bytes_uploaded=display.sample_uploaded_bytes;
    for(int n=0;n<12;++n)check(display.render(list,error),error);
    check(display.sample_uploads==uploads&&display.sample_uploaded_bytes==bytes_uploaded,"sample cache uploaded duplicate tables");
    check(display.sample_cache_hits>=24,"sample cache hit counter missing");
    Draw solid;solid.kind=Draw::copy;solid.texture={0xabcde0,1,1,std::make_shared<std::vector<uint8_t>>(std::initializer_list<uint8_t>{1,2,3,255})};
    solid.left=5;solid.top=7;solid.right=31;solid.bottom=29;solid.samples_x.assign(width,0);solid.samples_y.assign(height,0);
    DisplayList with_solid=list;with_solid.draws.insert(with_solid.draws.begin(),solid);
    const auto solids=display.solid_draws;check(display.render(with_solid,error),error);
    check(display.solid_draws==solids+1,"solid draw was not recognized");
    check(display.sample_uploads==uploads&&display.sample_uploaded_bytes==bytes_uploaded,"solid draw uploaded sampling tables");
    const auto uniforms=display.uniform_locations_cached;check(display.present(width,height,true,error),error);
    check(display.uniform_locations_cached==uniforms&&uniforms>=21,"present queried uniform locations");
    const auto establish_solid=[](){
        call("create 9 1024 576 0");call("fill 9 5 7 26 22 328965");
        call("extfill 9 13 11 11 10 16711935 113");
    };
    display_lists(false);call("reset");establish_solid();
    presented_cpu.clear();call("presentview 9 0 0 0 screen");const auto solid_expected=presented_cpu;
    const auto raw_expected=get(9).rgba;
    display_lists(false);call("reset");display_lists(true);gpu_precision_barrier(true);
    establish_solid();
    call("presentview 9 0 0 0 screen");
    auto legacy=submitted;
    size_t legacy_sample_bytes=0;
    for(auto& draw:legacy.draws){
        if(draw.texture.width!=1||draw.texture.height!=1)continue;
        check(draw.samples_x.empty()&&draw.samples_y.empty(),"published solid allocated sampling tables");
        draw.samples_x.assign(width,0);draw.samples_y.assign(height,0);
        legacy_sample_bytes+=(draw.samples_x.size()+draw.samples_y.size())*sizeof(int32_t);
    }
    check(legacy_sample_bytes==2*(width+height)*sizeof(int32_t),"solid fixture count");
    check(materialize(submitted)==solid_expected&&materialize(legacy)==solid_expected,"solid display-list recovery differs");
    const auto solid_producer=display.solid_draws;check(display.render(submitted,error),error);
    check(display.solid_draws==solid_producer+2&&display.sample_uploads==uploads&&display.sample_uploaded_bytes==bytes_uploaded,
          "producer solid uploaded sampling tables");
    std::vector<uint8_t> solid_actual;check(display.read(solid_actual,error),error);
    check(opaque(solid_actual)==solid_expected,"producer solid GLES frame differs");
    call("create 10 1024 576 0");call("copy 9 0 0 1024 576 10 0 0");
    check(gpu_pages.at(10).immutable_copy,"solid GPU page copy was not retained");
    gpu_materialize(10);
    check(get(10).rgba==raw_expected&&materialize(legacy,false)==raw_expected,"solid raw page recovery differs");
    return legacy_sample_bytes;
}
static void typed_barrier_checks(){
    const auto establish_pages=[](bool gpu,bool precise){
        display_lists(false);call("reset");display_lists(gpu);gpu_precision_barrier(precise);
        for(int page=1;page<=4;++page)call("create "+std::to_string(page)+" 24 16 0");
        call("fill 1 0 0 24 16 324508639");call("extcopy 1 0 0 12 12 2 0 0 1");
        call("fill 3 0 0 24 16 172819");call("fill 4 0 0 24 16 591751");
    };
    const std::pair<const char*,std::vector<int64_t>> cases[]={
        {"mulfill",{1,1,1,17,13,0x123456}},
        {"copy",{1,0,0,23,15,1,1,1}},
        {"extcopy",{1,0,0,24,16,2,0,0,17,3,1}},
    };
    for(const auto& [operation,values]:cases){
        const auto apply=[&](){
            check(majiro::pixels::command_typed(operation,values.data(),values.size())=="OK",operation);
        };
        establish_pages(false,false);apply();
        std::array<std::vector<uint8_t>,4> expected;
        for(int page=1;page<=4;++page)expected[page-1]=get(page).rgba;
        for(bool precise:{false,true}){
            establish_pages(true,precise);gpu_materializations=0;apply();
            check(gpu_materializations==(precise?1:3)&&gpu_last_replay_pages==gpu_materializations,
                  "typed software replay count");
            check(gpu_pages.size()==(precise?2:0),"typed software replayed unrelated pages");
            for(int page=1;page<=4;++page){
                gpu_materialize(page);check(get(page).rgba==expected[page-1],"typed software page differs");
            }
        }
    }
}
static void compare_upload_pixels(IntegerDisplay& partial,IntegerDisplay& full,const DisplayList& list){
    std::string error;
    check(partial.render(list,error),error);check(full.render(list,error),error);
    std::vector<uint8_t> actual,expected;
    check(partial.read(actual,error),error);check(full.read(expected,error),error);
    check(actual==expected&&opaque(actual)==materialize(list),"partial upload changed the rendered bytes");
}
static std::string partial_upload_checks(){
    constexpr int width=1024,height=576;
    constexpr size_t frame_bytes=size_t(width)*height*4;
    IntegerDisplay partial(true),full(false);
    display_lists(false);call("reset");display_lists(true);gpu_precision_barrier(true);
    const auto publish=[](int page){call("presentview "+std::to_string(page)+" 0 0 0 screen");return submitted;};
    call("create 11 1024 576 0");
    const auto initial=publish(11);
    check(initial.draws.front().texture.source_page==11,"page-backed source not marked for texture reuse");
    compare_upload_pixels(partial,full,initial);
    check(partial.draws==1&&partial.blits==0,"single batch copied its final target");
    check(partial.uploaded_bytes==frame_bytes&&partial.full_texture_uploads==1,"first texture requires complete initialization");
    call("set 11 7 8 1193046");call("set 11 860 451 6636321");
    const auto edited=publish(11);
    compare_upload_pixels(partial,full,edited);
    check(partial.uploaded_bytes==frame_bytes+8&&partial.partial_upload_regions==2&&partial.partial_texture_uploads==1,
          "two disjoint single-pixel changes should upload eight bytes");
    call("set 11 7 8 1193046");
    compare_upload_pixels(partial,full,publish(11));
    check(partial.unchanged_texture_versions==1&&partial.uploaded_bytes==frame_bytes+8,"identical snapshot should upload zero bytes");
    call("create 12 1024 576 0");call("copy 11 0 0 1024 576 12 0 0");call("set 12 960 500 654321");
    const auto replaced=publish(12);
    compare_upload_pixels(partial,full,replaced);
    check(partial.uploaded_bytes==frame_bytes+12&&partial.partial_upload_regions==3&&partial.partial_texture_uploads==2,
          "a replacement page in the same layer should upload its one changed pixel");
    check(full.uploaded_bytes==4*frame_bytes&&full.full_texture_uploads==4&&full.partial_texture_uploads==0,
          "full-upload fallback did not use four intact snapshots");
    const auto reading_full=full.uploaded_bytes,reading_partial=partial.uploaded_bytes;
    DisplayList mixed=initial;
    mixed.draws.front().right=width/2;
    mixed.draws.push_back(edited.draws.front());mixed.draws.back().left=width/2;
    const auto before_mixed=partial.blits;
    compare_upload_pixels(partial,full,mixed);
    check(partial.blits==before_mixed+1,"two batches should mirror only the first");
    check(partial.uploaded_bytes==reading_partial+frame_bytes+12,
          "live versions could not coexist while introducing an earlier snapshot");
    partial.invalidate();
    const auto before_reset_upload=partial.uploaded_bytes;
    compare_upload_pixels(partial,full,replaced);
    check(partial.uploaded_bytes==before_reset_upload+frame_bytes,"new context resources uploaded an incomplete texture");

    // An independently attached mask follows its own texture version.
    call("create 13 1024 576 0 8");call("antidata 12 13");
    call("set 13 960 500 255");
    const auto raw_base=publish(12);
    check(raw_base.draws.size()==1&&!raw_base.draws.front().mask.rgba&&
          !gpu_sources.count(TextureKey{13,-1,0}),"raw background cached the discarded mask");
    check(*raw_base.draws.front().texture.rgba==get(12).rgba,"raw background applied sprite alpha");
    const auto present_masked=[](){call("presentview 11 0 0 0 screen\n12 0 0 1024 576 0 0 1 1 0 0 0");return submitted;};
    compare_upload_pixels(partial,full,present_masked());
    check(submitted.draws.back().mask.rgba&&*submitted.draws.back().mask.rgba==get(13).rgba,
          "masked sprite lost its independent alpha after use as a background");
    const auto mask_before=partial.partial_upload_bytes;
    call("set 13 800 50 37");
    compare_upload_pixels(partial,full,present_masked());
    check(partial.partial_upload_bytes==mask_before+4,"one changed mask pixel should upload four bytes");

    // A checkerboard marks more than 48 fine tiles. Verify the coarsened
    // uploads reproduce the entire frame and are bounded by call budget.
    call("create 14 1024 576 0");compare_upload_pixels(partial,full,publish(14));
    const auto fragmented_before=partial.partial_upload_regions;
    for(int y=3;y<height;y+=32)for(int x=3+64*((y/32)%2);x<width;x+=128)
        call("set 14 "+std::to_string(x)+" "+std::to_string(y)+" 1");
    compare_upload_pixels(partial,full,publish(14));
    check(partial.partial_upload_regions-fragmented_before<=48,"fragmented update exceeded GL call budget");
    // An empty band must break a vertical run, even in the same column.
    // Include the last pixel of a partial tile and a one-tile horizontal gap.
    call("create 15 131 67 0");
    compare_upload_pixels(partial,full,publish(15));
    const auto gap_regions=partial.partial_upload_regions,gap_bytes=partial.partial_upload_bytes;
    call("set 15 130 0 1");call("set 15 130 66 2");call("set 15 0 66 3");
    compare_upload_pixels(partial,full,publish(15));
    check(partial.partial_upload_regions-gap_regions==3&&partial.partial_upload_bytes-gap_bytes==12,
          "clean bands or intervening tiles merged independent changes");
    partial.clear();full.clear();
    return "{\"full_bytes\":"+std::to_string(reading_full)+",\"partial_path_bytes\":"+std::to_string(reading_partial)+
        ",\"full_versions\":1,\"partial_versions\":2,\"unchanged_versions\":1,\"partial_regions\":3,\"partial_bytes\":12}";
}
static std::string partial_target_upload_checks(){
    constexpr int width=1024,height=576;
    constexpr size_t frame_bytes=size_t(width)*height*4;
    IntegerDisplay partial(true),full(false);
    std::string error;
    const auto readback=[&](const std::vector<uint8_t>& pixels){
        std::vector<uint8_t> actual;
        check(partial.read(actual,error)&&actual==pixels,"partial integer target differs from source bytes");
        check(full.read(actual,error)&&actual==pixels,"full integer target differs from source bytes");
    };
    const auto scene=[&](const std::vector<uint8_t>& pixels,int w,int h){
        check(partial.scene_frame(w,h,pixels,error),error);check(full.scene_frame(w,h,pixels,error),error);
        readback(pixels);
    };
    std::vector<uint8_t> pixels(frame_bytes);
    for(size_t n=0;n<pixels.size();++n)pixels[n]=uint8_t(n*37+12);
    scene(pixels,width,height);
    pixels[(7*width+5)*4+3]^=99;pixels[(486*width+924)*4+2]^=44;
    scene(pixels,width,height);scene(pixels,width,height);
    check(partial.full_texture_uploads==1&&partial.partial_texture_uploads==1&&partial.unchanged_texture_versions==1&&
          partial.partial_upload_regions==2&&partial.partial_upload_bytes==8,"CPU scene did not limit sparse/unchanged uploads");
    pixels[(350*width+740)*4]^=31;
    Draw copy;
    copy.kind=Draw::copy;
    copy.texture={41,width,height,std::make_shared<const std::vector<uint8_t>>(pixels),Texture::UploadOrigin::cpu_barrier};
    unit_rectangle(copy,width,height,0,0,width,height,0,0);
    const DisplayList barrier{width,height,0,1,{copy}};
    check(partial.render(barrier,error),error);check(full.render(barrier,error),error);readback(pixels);
    check(partial.bytes_by_origin[size_t(Texture::UploadOrigin::cpu_barrier)]==4,"composed-frame target did not reuse CPU scene bytes");
    scene(pixels,width,height);
    check(partial.unchanged_texture_versions==2&&partial.uploaded_bytes==frame_bytes+12&&full.uploaded_bytes==5*frame_bytes,
          "CPU scene did not reuse composed-frame target");
    const auto reading_full=full.uploaded_bytes,reading_partial=partial.uploaded_bytes;

    // A partial last draw has untouched borders and raw (non-opaque) alpha.
    // Exercise both physical targets, a subsequent CPU upload and readback.
    copy.texture.upload_origin=Texture::UploadOrigin::dynamic;
    copy.left=11;copy.top=17;copy.right=23;copy.bottom=25;
    const DisplayList patch{width,height,0x1199ffu,2,{copy}};
    const auto expected=materialize(patch,false);
    for(int i=0;i<2;++i){
        check(partial.render(patch,error),error);check(full.render(patch,error),error);
        readback(expected);
        check(partial.blits==0&&full.blits==0,"last patch was mirrored");
        scene(pixels,width,height);
    }
    const auto prior_full=partial.full_texture_uploads;
    const DisplayList ordinary_gpu{width,height,0x1199ffu,2,{}};
    check(partial.render(ordinary_gpu,error),error);check(full.render(ordinary_gpu,error),error);
    readback(materialize(ordinary_gpu,false));
    scene(pixels,width,height);
    check(partial.full_texture_uploads==prior_full+1,"ordinary GPU render did not invalidate the target snapshot");
    scene(pixels,height,width);
    check(partial.full_texture_uploads==prior_full+2,"same-sized storage with new dimensions reused the old target snapshot");
    partial.invalidate();
    scene(pixels,height,width);
    check(partial.full_texture_uploads==prior_full+3,"context invalidation did not clear the target snapshot");
    partial.clear();full.clear();
    return "{\"full_bytes\":"+std::to_string(reading_full)+",\"partial_path_bytes\":"+std::to_string(reading_partial)+
        ",\"full_versions\":1,\"partial_versions\":2,\"unchanged_versions\":2,\"partial_regions\":3,\"partial_bytes\":12}";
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
    Host host;host.load=[&](const std::string& name,bool){return images.at(name);};
    host.present_frame=[](int,int,const std::vector<uint8_t>& bytes,bool){presented_cpu=bytes;return true;};
    host.present=[](int,int,std::vector<uint8_t> bytes){presented_cpu=std::move(bytes);};
    host.display_list=[](const DisplayList& list){submitted=list;return true;};install(std::move(host));
    std::mt19937 random(0x10240576);
    for(int test=0;test<240;++test){
        const int width=1+random()%37,height=1+random()%29;
        install_image("source",width,height,random);install_image("destination",width,height,random);
        const bool masked=test%4==0;
        std::vector<std::string> setup={"load 1 "+std::to_string(test%2)+" source","load 2 0 destination"};
        if(masked){install_image("mask",width,height,random,true);setup.push_back("load8 3 1 mask");setup.push_back("antidata 1 3");}
        else if(test%3==0){setup.push_back("fill 1 0 0 "+std::to_string(width)+" "+std::to_string(height)+" "+std::to_string(random()));setup.push_back("extfill 1 -1 2 "+std::to_string(width)+" "+std::to_string(height)+" "+std::to_string(random())+" 113");}
        const int sx=int(random()%(width+4))-2,sy=int(random()%(height+4))-2;
        const int sw=1+random()%(width+2),sh=1+random()%(height+2),dx=int(random()%(width+4))-2,dy=int(random()%(height+4))-2;
        int dw=1+random()%(width+3),dh=1+random()%(height+3);
        if(test%6==0){dw=sw;dh=sh;}
        double xs=double(dw)/sw,ys=double(dh)/sh;
        if(test%17==0)xs=-xs;if(test%19==0)ys=-ys;
        compare(setup,modify(width,height,sx,sy,sw,sh,dx,dy,dw,dh,xs,ys),false);++scaled_cases;
    }
    std::ostringstream sumire;bool first=true;
    const int width=1024,height=576;
    for(int shape=0;shape<2;++shape){
        install_image("source",width,height,random);install_image("destination",width,height,random);
        const std::vector<std::string> setup={"load 1 0 source","load 2 0 destination","fill 1 3 2 37 29 32768"};
        const std::string request=shape==0?modify(width,height,4,3,1016,570,0,0,1024,576,1024.0/1016,576.0/570):
            modify(width,height,0,0,1024,576,4,3,1016,570,1016.0/1024,570.0/576);
        const auto result=compare(setup,request,true);
        check(result.scaled_draws==1,"SUMIRE scaled modify was not retained on the GPU");
        if(shape==0){check(result.baseline_materializations==3,"SUMIRE global barrier page count");check(result.current_materializations==1,"SUMIRE precise source materialization count");check(result.pending==3,"SUMIRE unrelated pages replayed");}
        if(!first)sumire<<',';first=false;sumire<<"{\"shape\":\""<<(shape==0?"enlarge_crop":"reduce_full")<<"\",\"width\":1024,\"height\":576,\"baseline_materializations\":"
            <<result.baseline_materializations<<",\"current_materializations\":"<<result.current_materializations<<",\"pending_after_modify\":"<<result.pending<<'}';
    }
    const auto solid_sample_bytes_saved=cache_checks();
    typed_barrier_checks();
    const auto partial_upload=partial_upload_checks();
    const auto partial_target_upload=partial_target_upload_checks();
    const char* renderer=reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::cout<<"{\"status\":\"passed\",\"assertions\":"<<checks<<",\"scaled_cases\":"<<scaled_cases
             <<",\"sample_uploads\":"<<display.sample_uploads<<",\"sample_uploaded_bytes\":"<<display.sample_uploaded_bytes
             <<",\"sample_cache_hits\":"<<display.sample_cache_hits<<",\"solid_draws\":"<<display.solid_draws
             <<",\"solid_sample_bytes_saved\":"<<solid_sample_bytes_saved
             <<",\"typed_barrier\":{\"cases\":3,\"global_pages_per_command\":3,\"precise_pages_per_command\":1}"
             <<",\"dynamic_texture_upload\":"<<partial_upload
             <<",\"composed_target_upload\":"<<partial_target_upload
             <<",\"uniform_locations_cached\":"<<display.uniform_locations_cached<<",\"renderer\":\""<<renderer<<"\",\"sumire\":["<<sumire.str()<<"]}";
    display.clear();eglMakeCurrent(egl,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(egl,surface);eglDestroyContext(egl,context);eglTerminate(egl);return 0;
}catch(const std::exception& error){std::cerr<<error.what();return 1;}}
