#pragma once
#include "../core/gles3_integer_display.hpp"
#include <SDL3/SDL.h>
#include <EGL/egl.h>
#include <functional>

namespace majiro::android_host {
class Gles3Display {
    EGLDisplay display_=EGL_NO_DISPLAY;
    EGLContext context_=EGL_NO_CONTEXT,sdl_context_=EGL_NO_CONTEXT;
    SDL_Renderer* renderer_=nullptr;
    bool certified_=false;
    uint64_t scene_revision_=0;
    bool cpu_scene_=false;
    GLuint cpu_video_=0;
    int cpu_video_width_=0,cpu_video_height_=0;
    struct Previous {EGLDisplay display;EGLContext context;EGLSurface draw,read;bool changed=false;};
    Previous retained_{};
    bool make_current(EGLDisplay display,EGLSurface draw,EGLSurface read,EGLContext context){
        const auto started=SDL_GetTicksNS();
        const bool ok=eglMakeCurrent(display,draw,read,context);
        context_switch_ns+=SDL_GetTicksNS()-started;
        ++context_switch_calls;
        return ok;
    }
    bool enter(Previous& previous,std::string& error){
        if(context_==EGL_NO_CONTEXT){error="GLES display not initialized";return false;}
        // Android replaces the EGLSurface when returning from Recents. EGL's
        // current-surface TLS may still name the destroyed surface even after
        // an empty SDL flush. Query the window-owned surface for every entry.
#if defined(__ANDROID__)
        const auto window=renderer_?SDL_GetRenderWindow(renderer_):nullptr;
        const auto surface=window?static_cast<EGLSurface>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window),SDL_PROP_WINDOW_ANDROID_SURFACE_POINTER,nullptr)):EGL_NO_SURFACE;
#else
        const auto surface=eglGetCurrentSurface(EGL_DRAW);
#endif
        const bool current=eglGetCurrentContext()==context_;
        // SDL can take back the thread and replace the window surface while
        // a presenter binding is retained. Its old restore target is stale.
        if(!current)retained_={};
        if(surface==EGL_NO_SURFACE){error="SDL Android EGL surface unavailable";return false;}
        if(current){
            if((eglGetCurrentSurface(EGL_DRAW)!=surface||eglGetCurrentSurface(EGL_READ)!=surface)&&
               !make_current(display_,surface,surface,context_)){
                error="rebind integer EGL surface: "+std::to_string(eglGetError());return false;
            }
            if(retained_.changed){retained_.draw=surface;retained_.read=surface;}
            return true;
        }
        if(renderer_){
            const auto started=SDL_GetTicksNS();
            const bool flushed=SDL_FlushRenderer(renderer_);
            renderer_flush_ns+=SDL_GetTicksNS()-started;
            if(!flushed){error=SDL_GetError();return false;}
        }
        if(eglGetCurrentDisplay()!=display_||eglGetCurrentContext()==EGL_NO_CONTEXT){error="SDL EGL context unavailable";return false;}
        // Restore SDL to the replacement surface too; never bind the retired
        // draw/read surface when leaving the shared presentation context.
        if(!make_current(display_,surface,surface,context_)){error="make integer EGL context current: "+std::to_string(eglGetError());return false;}
        previous={display_,sdl_context_,surface,surface,true};
        return true;
    }
    void leave(const Previous& previous,bool retain=false){
        if(!previous.changed)return;
        if(retain){retained_=previous;++context_retentions;return;}
        make_current(previous.display,previous.draw,previous.read,previous.context);retained_={};
    }
    bool surface_size(int& width,int& height,std::string& error){
        const auto surface=eglGetCurrentSurface(EGL_DRAW);EGLint w=0,h=0;
        if(surface==EGL_NO_SURFACE||!eglQuerySurface(display_,surface,EGL_WIDTH,&w)||!eglQuerySurface(display_,surface,EGL_HEIGHT,&h)){
            error="query EGL presentation surface: "+std::to_string(eglGetError());return false;}
        width=w;height=h;return true;
    }
    bool swap(std::string& error){
        const auto surface=eglGetCurrentSurface(EGL_DRAW);
        const auto started=SDL_GetTicksNS();
        const bool ok=eglSwapBuffers(display_,surface);
        const auto duration_ns=SDL_GetTicksNS()-started;
        swap_ns+=duration_ns;
        if(swap_timing)swap_timing(duration_ns/1000);
        if(ok){++swaps;return true;}
        error="swap integer EGL surface: "+std::to_string(eglGetError());return false;
    }
    std::array<float,4> output_view(int width,int height){
        SDL_FRect view{};
        if(SDL_GetRenderLogicalPresentationRect(renderer_,&view)&&view.w>0&&view.h>0)
            return {view.x,float(height)-view.y-view.h,view.w,view.h};
        return {0,0,float(width),float(height)};
    }
    bool logical_size(int output_width,int output_height,int& width,int& height,std::string& error){
        SDL_RendererLogicalPresentation mode;
        if(!SDL_GetRenderLogicalPresentation(renderer_,&width,&height,&mode)){
            error=SDL_GetError();return false;
        }
        if(mode==SDL_LOGICAL_PRESENTATION_DISABLED){width=output_width;height=output_height;}
        if(width<=0||height<=0){error="invalid logical presentation dimensions";return false;}
        return true;
    }
public:
    majiro::render::IntegerDisplay pixels;
    uint64_t swaps=0;
    uint64_t swap_ns=0,context_switch_calls=0,context_switch_ns=0,renderer_flush_ns=0,context_retentions=0;
    void (*swap_timing)(uint64_t duration_us)=nullptr;
    bool initialize(SDL_Renderer* renderer,std::string& error){
        if(context_!=EGL_NO_CONTEXT)return certified_;
        renderer_=renderer;
        if(!SDL_FlushRenderer(renderer)){error=SDL_GetError();return false;}
        display_=eglGetCurrentDisplay();const auto shared=eglGetCurrentContext();sdl_context_=shared;
        if(display_==EGL_NO_DISPLAY||shared==EGL_NO_CONTEXT){error="SDL renderer does not expose an EGL share context";return false;}
        EGLint id=0;if(!eglQueryContext(display_,shared,EGL_CONFIG_ID,&id)){error="query SDL EGL configuration";return false;}
        const EGLint attributes[]={EGL_CONFIG_ID,id,EGL_NONE};EGLConfig config{};EGLint count=0;
        if(!eglChooseConfig(display_,attributes,&config,1,&count)||count!=1){error="SDL EGL configuration unavailable";return false;}
        const EGLint context_attributes[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
        if(!eglBindAPI(EGL_OPENGL_ES_API)){error="bind GLES API";return false;}
        context_=eglCreateContext(display_,config,shared,context_attributes);
        if(context_==EGL_NO_CONTEXT){error="create shared GLES3 context: "+std::to_string(eglGetError());return false;}
        Previous previous;bool ok=enter(previous,error);
        if(ok){
            ok=pixels.initialize(error);
            if(ok){
                auto stats=std::tie(pixels.uploads,pixels.uploaded_bytes,pixels.sample_uploaded_bytes,
                    pixels.sample_uploads,pixels.sample_cache_hits,pixels.solid_draws,
                    pixels.frames,pixels.draws,pixels.evictions,pixels.blits,pixels.uploads_by_origin,
                    pixels.bytes_by_origin,pixels.upload_ns,pixels.offscreen_ns,
                    pixels.full_texture_uploads,pixels.partial_texture_uploads,pixels.unchanged_texture_versions,
                    pixels.partial_upload_regions,pixels.partial_upload_bytes);
                const auto saved=std::apply([](auto... values){return std::make_tuple(values...);},stats);
                auto bytes=std::make_shared<std::vector<uint8_t>>(std::initializer_list<uint8_t>{10,20,30,128});
                majiro::render::Draw draw;draw.texture={1,1,1,bytes};draw.source_alpha=true;
                majiro::render::unit_rectangle(draw,1,1,0,0,1,1,0,0);
                majiro::render::DisplayList list{1,1,0x003c2814u,1,{draw}};
                std::vector<uint8_t> result;ok=pixels.render(list,error)&&pixels.read(result,error);
                const std::vector<uint8_t> expected{uint8_t((20u*128+10u*129)>>8),uint8_t((40u*128+20u*129)>>8),
                    uint8_t((60u*128+30u*129)>>8),uint8_t((255u*128+128u*129)>>8)};
                if(ok&&result!=expected){error="GLES3 integer pixel self-test failed";ok=false;}
                // Exercise retained textures, resize, CPU uploads and clipped
                // layers on this driver's actual shared context before use.
                for(int n=0;ok&&n<12;++n){
                    const int w=17+n%2,h=13+n%3;
                    auto source=std::make_shared<std::vector<uint8_t>>(size_t(w)*h*4);
                    for(size_t p=0;p<source->size();++p)(*source)[p]=uint8_t(p*37+n*19);
                    majiro::render::Draw layer;layer.texture={uint64_t(n+2),w,h,source};layer.source_alpha=true;
                    majiro::render::unit_rectangle(layer,w,h,0,0,w,h,n%5-2,n%3-1);
                    majiro::render::DisplayList probe{w,h,uint32_t(n*7123),uint64_t(n+2),{layer}};
                    std::vector<uint8_t> reference(size_t(w)*h*4);
                    for(size_t at=0;at<reference.size();at+=4){reference[at]=uint8_t(probe.clear);reference[at+1]=uint8_t(probe.clear>>8);
                        reference[at+2]=uint8_t(probe.clear>>16);reference[at+3]=255;}
                    for(int y=layer.top;y<layer.bottom;++y)for(int x=layer.left;x<layer.right;++x){
                        const auto from=(size_t(y+layer.offset_y)*w+x+layer.offset_x)*4,to=(size_t(y)*w+x)*4;
                        const auto* source=layer.texture.rgba->data()+from;auto* destination=reference.data()+to;
                        const unsigned transparency=255-source[3];if(transparency>=255)continue;
                        for(int c=0;c<4;++c)destination[c]=uint8_t(transparency==0?source[c]:
                            (unsigned(destination[c])*(transparency+1)+source[c]*(256-transparency))>>8);
                    }
                    for(size_t p=3;p<reference.size();p+=4)reference[p]=255;
                    if(!pixels.scene_frame(w,h,reference,error)||!pixels.render(probe,error)||!pixels.read(result,error)){
                        ok=false;break;
                    }
                    for(size_t p=3;p<result.size();p+=4)result[p]=255;
                    if(result!=reference){error="GLES3 retained/resize/CPU fallback self-test failed";ok=false;}
                }
                pixels.invalidate();stats=saved;
            }
            if(!ok)pixels.clear();leave(previous);
        }
        if(!ok){eglDestroyContext(display_,context_);context_=EGL_NO_CONTEXT;return false;}
        certified_=true;return true;
    }
    EGLDisplay shared_display()const{return certified_?display_:EGL_NO_DISPLAY;}
    EGLContext shared_context()const{return certified_?context_:EGL_NO_CONTEXT;}
    bool with_context(const std::function<bool()>& action,std::string& error,bool retain=false){
        Previous previous;if(!enter(previous,error))return false;
        const auto restore=[&]{leave(previous.changed?previous:retained_);};
        try{const bool ok=action();if(ok&&retain)leave(previous,true);else restore();return ok;}
        catch(...){restore();throw;}
    }
    bool prepare_list(SDL_Renderer* renderer,const majiro::render::DisplayList& list,std::string& error){
        if(!initialize(renderer,error))return false;
        return with_context([&]{cpu_scene_=false;return pixels.render(list,error);},error,true);
    }
    bool draw(SDL_Renderer* renderer,const majiro::render::DisplayList& list,std::string& error,bool prepared=false){
        if(!initialize(renderer,error))return false;
        return with_context([&]{
            // Exposure and shared overlays change the window, not the list's
            // integer target. CPU uploads or reinitialization replace it.
            if(!prepared||cpu_scene_||pixels.width()!=list.width||pixels.height()!=list.height){
                cpu_scene_=false;
                if(!pixels.render(list,error))return false;
            }
            int w,h;if(!surface_size(w,h,error))return false;
            const auto view=output_view(w,h);
            return pixels.present(w,h,true,error,&view)&&swap(error);
        },error,true);
    }
    bool scene_frame(SDL_Renderer* renderer,int width,int height,const std::vector<uint8_t>& bytes,uint64_t revision,std::string& error){
        if(!initialize(renderer,error))return false;
        if(cpu_scene_&&scene_revision_==revision&&pixels.width()==width&&pixels.height()==height)return true;
        return with_context([&]{
            if(bytes.empty()||width<=0||height<=0){pixels.invalidate();cpu_scene_=true;scene_revision_=revision;return true;}
            const bool ok=pixels.scene_frame(width,height,bytes,error);if(ok){cpu_scene_=true;scene_revision_=revision;}return ok;},error,true);
    }
    bool capture_scene(std::vector<uint8_t>& bytes,int& width,int& height,std::string& error){
        return with_context([&]{width=pixels.width();height=pixels.height();
            if(!width||!height){bytes.clear();return true;}
            if(!pixels.read(bytes,error))return false;
            for(size_t n=3;n<bytes.size();n+=4)bytes[n]=255;return true;},error);
    }
    // CPU rasterization and CPU movie fallback keep the same window swap
    // owner as display lists. SDL only swaps when GLES initialization fails.
    bool draw_cpu(SDL_Renderer* renderer,int width,int height,const std::vector<uint8_t>* scene,
                  uint64_t revision,const std::vector<uint8_t>* video,int video_width,int video_height,
                  const SDL_FRect& rectangle,std::string& error,bool video_unchanged=false){
        if(!initialize(renderer,error))return false;
        if(scene&&!scene_frame(renderer,width,height,*scene,revision,error))return false;
        return with_context([&]{int w,h;if(!surface_size(w,h,error))return false;
            const auto view=output_view(w,h);
            if(!pixels.present(w,h,scene!=nullptr,error,&view))return false;
            if(video){
                if(video_width<=0||video_height<=0||uint64_t(video_width)*video_height*4!=video->size()){
                    error="invalid CPU movie frame";return false;}
                // A scene-only refresh still needs the overlay, but the last
                // successfully presented movie texels can stay resident.
                const bool resize=!cpu_video_||cpu_video_width_!=video_width||cpu_video_height_!=video_height;
                if(resize||!video_unchanged){
                    const bool create=!cpu_video_;
                    if(create)glGenTextures(1,&cpu_video_);
                    glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,cpu_video_);
                    if(create){
                        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
                    }
                    glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
                    const auto upload_started=SDL_GetTicksNS();
                    if(resize){
                        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,video_width,video_height,0,GL_RGBA,GL_UNSIGNED_BYTE,video->data());
                        cpu_video_width_=video_width;cpu_video_height_=video_height;
                    }else glTexSubImage2D(GL_TEXTURE_2D,0,0,0,video_width,video_height,GL_RGBA,GL_UNSIGNED_BYTE,video->data());
                    pixels.upload_ns+=SDL_GetTicksNS()-upload_started;
                    pixels.record_upload(video->size(),majiro::render::Texture::UploadOrigin::dynamic);
                    ++pixels.full_texture_uploads;
                }
                // Movie rectangles belong to the current SDL client, even
                // when the retained CPU scene has a different resolution.
                int logical_w=0,logical_h=0;
                if(!logical_size(w,h,logical_w,logical_h,error))return false;
                if(!pixels.overlay(cpu_video_,video_width,video_height,rectangle.x,rectangle.y,rectangle.w,rectangle.h,
                    w,h,logical_w,logical_h,error,&view,true))return false;
            }
            return swap(error);},error,true);
    }
    bool draw_shared(SDL_Renderer* renderer,GLuint texture,int width,int height,const SDL_FRect& rectangle,
                     bool show_scene,std::string& error){
        if(!initialize(renderer,error))return false;
        return with_context([&]{int w,h;if(!surface_size(w,h,error))return false;const auto view=output_view(w,h);
            if(!pixels.present(w,h,show_scene,error,&view))return false;
            if(!texture)return swap(error);
            // A previous GPU list may still be 960x544 while the movie
            // client is 480x272. Texture storage cannot define this scale.
            int logical_width=0,logical_height=0;
            if(!logical_size(w,h,logical_width,logical_height,error))return false;
            return pixels.overlay(texture,width,height,rectangle.x,rectangle.y,rectangle.w,rectangle.h,w,h,logical_width,logical_height,error,&view)&&swap(error);},error,true);
    }
    void invalidate(){
        if(context_==EGL_NO_CONTEXT)return;
        std::string ignored;if(!with_context([&]{if(cpu_video_)glDeleteTextures(1,&cpu_video_);pixels.clear();return true;},ignored))pixels.abandon();
        if(retained_.changed){make_current(retained_.display,retained_.draw,retained_.read,retained_.context);retained_={};}
        cpu_video_=0;cpu_video_width_=cpu_video_height_=0;
        eglDestroyContext(display_,context_);context_=EGL_NO_CONTEXT;sdl_context_=EGL_NO_CONTEXT;
        display_=EGL_NO_DISPLAY;certified_=false;renderer_=nullptr;cpu_scene_=false;
    }
};
}
