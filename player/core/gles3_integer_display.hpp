#pragma once
#include "display_list.hpp"
#include <GLES3/gl3.h>
#include <array>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <functional>

namespace majiro::render {
// Requires a current, privately owned ES3 context. Logical row zero is stored
// in GL texel row zero. Only the final device presentation flips this axis.
class IntegerDisplay {
    using Clock=std::chrono::steady_clock;
    struct TimedScope {
        uint64_t& nanoseconds;
        Clock::time_point began=Clock::now();
        ~TimedScope(){nanoseconds+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-began).count();}
    };
    struct Entry { GLuint name=0;size_t bytes=0;uint64_t used=0; };
    std::map<uint64_t,Entry> entries_;
    GLuint program_=0,screen_program_=0,video_program_=0,vao_=0;
    GLuint targets_[2]{},fbos_[2]{},maps_[2]{};
    GLuint glyph_program_=0,glyph_table_=0;
    int glyph_table_rows_=0;
    static constexpr int glyph_tile_size=16,glyph_table_width=256;
    using GlyphRecord=std::array<GLint,4>;
    std::vector<GlyphRecord> glyph_records_;
    std::vector<GLint> glyph_tile_counts_;
    struct GlyphUniforms {
        GLint color,scale,columns,origin;
    } glyph_uniforms_{};
    int width_=0,height_=0,max_texture_=0;
    size_t bytes_=0;
    uint64_t clock_=0;
    uint64_t copied_identity_=0;
    struct Uniforms {
        GLint previous,source,mask,xmap,ymap,bounds,offset,mapped,hasmask,alpha,effective,kind,mode,anti,color;
    } u_{};
    static constexpr const char* vertex_=R"(#version 300 es
void main(){ vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
gl_Position=vec4(p*2.0-1.0,0.0,1.0); }
)";
    static constexpr const char* fragment_=R"(#version 300 es
precision highp float; precision highp int;
uniform highp usampler2D previousPixels,sourcePixels,maskPixels;
uniform highp isampler2D xSamples,ySamples;
uniform ivec4 bounds;uniform ivec2 offset;uniform bool mapped,hasMask,sourceAlpha,effectiveAlpha;
uniform int kind,mode,anti;uniform uvec4 color;
layout(location=0) out uvec4 outputPixel;
uvec4 blendPixel(uvec4 d,uvec4 s,uint t){ return (d*(t+1u)+s*(256u-t))>>8; }
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy);uvec4 d=texelFetch(previousPixels,p,0);outputPixel=d;
 if(p.x<bounds.x||p.y<bounds.y||p.x>=bounds.z||p.y>=bounds.w)return;
 ivec2 q=mapped?ivec2(texelFetch(xSamples,ivec2(p.x,0),0).r,texelFetch(ySamples,ivec2(p.y,0),0).r):p+offset;
 if(q.x<0||q.y<0)return;
 uvec4 s=texelFetch(sourcePixels,q,0);
 uint a=hasMask?255u-texelFetch(maskPixels,q,0).r:s.a;
 if(kind==1){if(sourceAlpha||hasMask)s.a=a;outputPixel=s;return;}
 if(kind==2){
  uint t=255u-((a*(color.a+1u))>>8);s.rgb=(s.rgb*(color.rgb+1u))>>8;s.a=a;
  if(t==255u)return;outputPixel=t==0u?s:blendPixel(d,s,t);return;
 }
 if(kind==3||kind==4){
  uint t=255u-a*color.a/255u;if(t==255u)return;
  if(kind==3)s=uvec4(color.rgb,255u);
  outputPixel=t==0u?s:blendPixel(d,s,t);return;
 }
 if(kind==0&&(mode==1||mode==3||mode==4)){
  uint t=uint(anti);
  if(mode==1)outputPixel=min(uvec4(255u),d+(anti==0?s:(s*(255u-t))>>8));
  else if(mode==3)outputPixel=uvec4(((((s.rgb+1u)*d.rgb)>>8)*(255u-t)+d.rgb*(t+1u))>>8,d.a);
  else outputPixel=anti==0?max(d,s):(max(d,s)*(256u-t)+d*t)>>8;
  return;
 }
 uint t=(sourceAlpha||hasMask?255u-a:0u)+uint(anti);
 if(t>=255u||((sourceAlpha||hasMask)&&anti>0&&t>=254u))return;
 if(effectiveAlpha)s.a=a;
 outputPixel=t==0u?s:blendPixel(d,s,t);
}
)";
    static constexpr const char* glyph_fragment_=R"(#version 300 es
precision highp float;
precision highp int;
uniform highp usampler2D previousPixels,glyphMasks;
uniform highp isampler2D entries;
uniform uvec4 color;
uniform int scale,tileColumns;
uniform ivec2 tileOrigin;
layout(location=0) out uvec4 outputPixel;

const ivec2 outlineOffsets[8]=ivec2[8](
    ivec2(-1,-1),ivec2(0,-1),ivec2(1,-1),ivec2(-1,0),
    ivec2(1,0),ivec2(-1,1),ivec2(0,1),ivec2(1,1));
ivec4 recordAt(int index){return texelFetch(entries,ivec2(index%256,index/256),0);}
bool inside(ivec2 p,int edge){
    return all(greaterThanEqual(p,ivec2(0)))&&all(lessThan(p,ivec2(edge)));
}
uvec2 glyphAlpha(ivec2 p){
    uvec4 pair=texelFetch(glyphMasks,ivec2(p.x,p.y/2),0);
    return (p.y%2==0)?pair.rg:pair.ba;
}
uvec4 blended(uvec4 destination,uvec4 source,uint alpha){
    uint anti=255u-alpha*color.a/255u;
    if(anti==255u)return destination;
    if(anti==0u)return source;
    return (destination*(anti+1u)+source*(256u-anti))>>8;
}
void main(){
    ivec2 point=ivec2(gl_FragCoord.xy);
    uvec4 result=texelFetch(previousPixels,point,0);
    ivec2 atlasSize=textureSize(glyphMasks,0);
    int outlineRow=atlasSize.y-(256+atlasSize.x-1)/atlasSize.x;
    ivec2 tile=(point-tileOrigin)/16;
    ivec2 range=recordAt(tile.y*tileColumns+tile.x).xy;
    int edge=16*scale;
    for(int index=range.x;index<range.y;++index){
        ivec3 glyph=recordAt(index).xyz;
        ivec2 local=point-glyph.yz;
        if(!inside(local+scale,edge+2*scale))continue;
        ivec2 slot=ivec2(glyph.x%64,glyph.x/64)*edge;
        for(int pass=0;pass<8;++pass){
            ivec2 pixel=local-outlineOffsets[pass]*scale;
            if(!inside(pixel,edge))continue;
            uint alpha=glyphAlpha(slot+pixel).g;
            if(alpha!=0u){
                int ink=int(alpha);
                uvec3 rgb=texelFetch(glyphMasks,ivec2(ink%atlasSize.x,outlineRow+ink/atlasSize.x),0).rgb;
                result=blended(result,uvec4(rgb,alpha),alpha);
            }
        }
        if(inside(local,edge)){
            uint alpha=glyphAlpha(slot+local).r;
            result=blended(result,uvec4(color.rgb,255u),alpha);
        }
    }
    outputPixel=result;
}
)";
    static constexpr const char* screen_fragment_=R"(#version 300 es
precision highp float;precision highp int;
uniform highp usampler2D pixels;uniform ivec2 logicalSize;uniform vec4 viewportRect;
layout(location=0)out vec4 outputPixel;
void main(){vec2 p=(gl_FragCoord.xy-viewportRect.xy)/viewportRect.zw;
if(any(lessThan(p,vec2(0.0)))||any(greaterThanEqual(p,vec2(1.0))))discard;
vec2 samplePoint=vec2(p.x,1.0-p.y)*vec2(logicalSize)-0.5;
ivec2 q=ivec2(floor(samplePoint)),hi=logicalSize-1;vec2 f=fract(samplePoint);
vec3 a=vec3(texelFetch(pixels,clamp(q,ivec2(0),hi),0).rgb);
vec3 b=vec3(texelFetch(pixels,clamp(q+ivec2(1,0),ivec2(0),hi),0).rgb);
vec3 c=vec3(texelFetch(pixels,clamp(q+ivec2(0,1),ivec2(0),hi),0).rgb);
vec3 d=vec3(texelFetch(pixels,clamp(q+ivec2(1,1),ivec2(0),hi),0).rgb);
outputPixel=vec4(mix(mix(a,b,f.x),mix(c,d,f.x),f.y)/255.0,1.0);}
)";
    static constexpr const char* video_fragment_=R"(#version 300 es
precision highp float;precision highp int;
uniform sampler2D pixels;uniform ivec2 logicalSize;uniform vec4 viewportRect;uniform bool flipY;
layout(location=0)out vec4 outputPixel;
void main(){vec2 p=(gl_FragCoord.xy-viewportRect.xy)/viewportRect.zw;
if(any(lessThan(p,vec2(0.0)))||any(greaterThanEqual(p,vec2(1.0))))discard;
outputPixel=vec4(texture(pixels,vec2(p.x,flipY?1.0-p.y:p.y)).rgb,1.0);}
)";
    static bool error_check(std::string& error,const char* operation){
        const auto code=glGetError();if(code==GL_NO_ERROR)return true;
        error=std::string(operation)+": GLES error "+std::to_string(code);return false;
    }
    static GLuint compile(GLenum type,const char* source,std::string& error){
        GLuint shader=glCreateShader(type);glShaderSource(shader,1,&source,nullptr);glCompileShader(shader);
        GLint success=0;glGetShaderiv(shader,GL_COMPILE_STATUS,&success);
        if(!success){char log[4096]{};glGetShaderInfoLog(shader,sizeof(log),nullptr,log);error=log;glDeleteShader(shader);return 0;}
        return shader;
    }
    static GLuint link(const char* fragment,std::string& error){
        GLuint vertex=compile(GL_VERTEX_SHADER,vertex_,error);if(!vertex)return 0;
        GLuint pixel=compile(GL_FRAGMENT_SHADER,fragment,error);if(!pixel){glDeleteShader(vertex);return 0;}
        GLuint program=glCreateProgram();glAttachShader(program,vertex);glAttachShader(program,pixel);glLinkProgram(program);
        glDeleteShader(vertex);glDeleteShader(pixel);GLint success=0;glGetProgramiv(program,GL_LINK_STATUS,&success);
        if(!success){char log[4096]{};glGetProgramInfoLog(program,sizeof(log),nullptr,log);error=log;glDeleteProgram(program);return 0;}
        return program;
    }
    static void bind(GLuint texture,int unit){glActiveTexture(GL_TEXTURE0+unit);glBindTexture(GL_TEXTURE_2D,texture);}
    static void parameters(){
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    bool resize(int width,int height,std::string& error){
        if(width==width_&&height==height_)return true;
        if(width<=0||height<=0||width>max_texture_||height>max_texture_||uint64_t(width)*height>16u*1024*1024){error="integer framebuffer dimensions unsupported";return false;}
        release_targets();width_=width;height_=height;
        glGenTextures(2,targets_);glGenFramebuffers(2,fbos_);glGenTextures(2,maps_);
        for(int n=0;n<2;++n){
            bind(targets_[n],0);parameters();glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8UI,width,height);
            glBindFramebuffer(GL_FRAMEBUFFER,fbos_[n]);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,targets_[n],0);
            if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){error="RGBA8UI framebuffer unavailable";release_targets();return false;}
            bind(maps_[n],3+n);parameters();glTexStorage2D(GL_TEXTURE_2D,1,GL_R32I,n==0?width:height,1);
        }
        return error_check(error,"create integer framebuffer");
    }
    void release_targets(){glDeleteTextures(2,targets_);glDeleteFramebuffers(2,fbos_);glDeleteTextures(2,maps_);
        targets_[0]=targets_[1]=fbos_[0]=fbos_[1]=maps_[0]=maps_[1]=0;width_=height_=0;copied_identity_=0;}
    static bool valid(const Texture& texture){return texture.identity&&texture.rgba&&texture.width>0&&texture.height>0&&
        uint64_t(texture.width)*texture.height*4==texture.rgba->size();}
    bool resident(const Texture& texture,const std::set<uint64_t>& pinned,std::string& error){
        if(entries_.count(texture.identity))return true;
        TimedScope timing{upload_ns};
        if(!valid(texture)||texture.width>max_texture_||texture.height>max_texture_){error="integer texture dimensions invalid";return false;}
        while(bytes_+texture.rgba->size()>budget){
            auto victim=entries_.end();for(auto it=entries_.begin();it!=entries_.end();++it)
                if(!pinned.count(it->first)&&(victim==entries_.end()||it->second.used<victim->second.used))victim=it;
            if(victim==entries_.end()){error="integer resident texture budget exhausted";return false;}
            glDeleteTextures(1,&victim->second.name);bytes_-=victim->second.bytes;entries_.erase(victim);++evictions;
        }
        GLuint name=0;glGenTextures(1,&name);bind(name,1);parameters();
        glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8UI,texture.width,texture.height);
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,texture.width,texture.height,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,texture.rgba->data());
        if(!error_check(error,"upload integer texture")){glDeleteTextures(1,&name);return false;}
        entries_.emplace(texture.identity,Entry{name,texture.rgba->size(),++clock_});bytes_+=texture.rgba->size();
        record_upload(texture.rgba->size(),texture.upload_origin);return true;
    }
    void state(){glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glBindVertexArray(vao_);}
    void upload_target(const std::vector<uint8_t>& bytes){
        TimedScope timing{upload_ns};
        bind(targets_[0],0);glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width_,height_,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,bytes.data());
    }
    bool draw_glyph_batch(const Draw& draw,GLuint atlas,std::string& error){
        if(!draw.glyphs||draw.glyphs->scale<1||draw.glyphs->scale>4||draw.glyphs->positions.size()>1024){
            error="invalid glyph batch";return false;
        }
        if(!glyph_program_){
            glyph_program_=link(glyph_fragment_,error);
            if(!glyph_program_)return false;
            glGenTextures(1,&glyph_table_);
            bind(glyph_table_,5);parameters();
            glUseProgram(glyph_program_);
            auto uniform=[&](const char* name){return glGetUniformLocation(glyph_program_,name);};
            glUniform1i(uniform("previousPixels"),0);
            glUniform1i(uniform("glyphMasks"),1);
            glUniform1i(uniform("entries"),5);
            glyph_uniforms_={uniform("color"),uniform("scale"),
                uniform("tileColumns"),uniform("tileOrigin")};
        }
        const auto columns=(draw.right-draw.left+glyph_tile_size-1)/glyph_tile_size;
        const auto rows=(draw.bottom-draw.top+glyph_tile_size-1)/glyph_tile_size;
        const auto tile_count=size_t(columns)*rows;
        glyph_tile_counts_.assign(tile_count,0);
        struct Span { GlyphRecord record;int first_column,last_column,first_row,last_row; };
        std::array<Span,1024> spans;
        size_t span_count=0;
        const int scale=draw.glyphs->scale,extent=17*scale;
        for(const auto& glyph:draw.glyphs->positions){
            const int64_t x=int64_t(glyph.x)-draw.offset_x,y=int64_t(glyph.y)-draw.offset_y;
            const auto left=std::max<int64_t>(draw.left,x-scale),top=std::max<int64_t>(draw.top,y-scale);
            const auto right=std::min<int64_t>(draw.right,x+extent),bottom=std::min<int64_t>(draw.bottom,y+extent);
            if(left>=right||top>=bottom)continue;
            spans[span_count++]={{glyph.slot,int(x),int(y),0},int(left-draw.left)/glyph_tile_size,
                int(right-1-draw.left)/glyph_tile_size,int(top-draw.top)/glyph_tile_size,
                int(bottom-1-draw.top)/glyph_tile_size};
        }
        const auto for_tiles=[&](const Span& span,const auto& operation){
            for(int row=span.first_row;row<=span.last_row;++row)
                for(int column=span.first_column;column<=span.last_column;++column)
                    operation(size_t(row)*columns+column);
        };
        for(size_t n=0;n<span_count;++n)for_tiles(spans[n],[&](size_t tile){++glyph_tile_counts_[tile];});
        glyph_records_.resize(tile_count);
        GLint end=GLint(tile_count);
        for(size_t tile=0;tile<tile_count;++tile){
            const GLint begin=end;
            end+=glyph_tile_counts_[tile];
            glyph_tile_counts_[tile]=begin;
            glyph_records_[tile]={begin,end,0,0};
        }
        const int table_rows=(end+glyph_table_width-1)/glyph_table_width;
        if(table_rows>max_texture_){error="glyph tile table exceeds GLES texture limits";return false;}
        glyph_records_.resize(size_t(table_rows)*glyph_table_width);
        for(size_t n=0;n<span_count;++n)for_tiles(spans[n],[&](size_t tile){
            glyph_records_[glyph_tile_counts_[tile]++]=spans[n].record;
        });
        bind(glyph_table_,5);
        if(table_rows>glyph_table_rows_){
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32I,glyph_table_width,table_rows,0,GL_RGBA_INTEGER,GL_INT,nullptr);
            glyph_table_rows_=table_rows;
        }
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,glyph_table_width,table_rows,GL_RGBA_INTEGER,GL_INT,glyph_records_.data());
        sample_uploaded_bytes+=glyph_records_.size()*sizeof(GlyphRecord);
        glUseProgram(glyph_program_);
        bind(atlas,1);
        const auto& u=glyph_uniforms_;
        glUniform4ui(u.color,uint8_t(draw.color),uint8_t(draw.color>>8),uint8_t(draw.color>>16),uint8_t(draw.color>>24));
        glUniform1i(u.scale,scale);glUniform1i(u.columns,columns);glUniform2i(u.origin,draw.left,draw.top);
        glScissor(draw.left,draw.top,draw.right-draw.left,draw.bottom-draw.top);
        glDrawArrays(GL_TRIANGLES,0,3);
        glUseProgram(program_);
        return true;
    }
public:
    static constexpr size_t budget=128u*1024*1024;
    uint64_t uploads=0,uploaded_bytes=0,sample_uploaded_bytes=0,frames=0,draws=0,evictions=0,blits=0;
    std::array<uint64_t,size_t(Texture::UploadOrigin::count)> uploads_by_origin{},bytes_by_origin{};
    uint64_t upload_ns=0,offscreen_ns=0;
    void record_upload(size_t bytes,Texture::UploadOrigin origin){
        ++uploads;uploaded_bytes+=bytes;
        ++uploads_by_origin[size_t(origin)];bytes_by_origin[size_t(origin)]+=bytes;
    }
    IntegerDisplay()=default;IntegerDisplay(const IntegerDisplay&)=delete;IntegerDisplay& operator=(const IntegerDisplay&)=delete;
    bool initialized()const{return program_!=0;}
    int width()const{return width_;}int height()const{return height_;}
    size_t bytes()const{return bytes_;}
    bool initialize(std::string& error){
        if(program_)return true;
        GLint major=0;glGetIntegerv(GL_MAJOR_VERSION,&major);glGetIntegerv(GL_MAX_TEXTURE_SIZE,&max_texture_);
        if(major<3){error="GLES 3 integer textures unavailable";return false;}
        program_=link(fragment_,error);if(!program_)return false;
        screen_program_=link(screen_fragment_,error);video_program_=link(video_fragment_,error);
        if(!screen_program_||!video_program_){clear();return false;}
        glGenVertexArrays(1,&vao_);
        auto uniform=[&](const char* name){return glGetUniformLocation(program_,name);};
        u_={uniform("previousPixels"),uniform("sourcePixels"),uniform("maskPixels"),uniform("xSamples"),uniform("ySamples"),
            uniform("bounds"),uniform("offset"),uniform("mapped"),uniform("hasMask"),uniform("sourceAlpha"),uniform("effectiveAlpha"),
            uniform("kind"),uniform("mode"),uniform("anti"),uniform("color")};
        return error_check(error,"initialize integer display");
    }
    void invalidate(){
        for(auto& entry:entries_)glDeleteTextures(1,&entry.second.name);entries_.clear();bytes_=0;release_targets();
    }
    // EGL_CONTEXT_LOST can prevent making the old context current. Forget
    // its names without issuing GL calls into SDL's unrelated current state.
    void abandon(){entries_.clear();bytes_=0;width_=height_=max_texture_=0;copied_identity_=0;
        program_=screen_program_=video_program_=vao_=0;
        glyph_program_=glyph_table_=0;glyph_table_rows_=0;
        for(int n=0;n<2;++n)targets_[n]=fbos_[n]=maps_[n]=0;}
    void clear(){invalidate();if(program_)glDeleteProgram(program_);if(screen_program_)glDeleteProgram(screen_program_);
        if(video_program_)glDeleteProgram(video_program_);if(vao_)glDeleteVertexArrays(1,&vao_);
        if(glyph_program_)glDeleteProgram(glyph_program_);if(glyph_table_)glDeleteTextures(1,&glyph_table_);
        glyph_program_=glyph_table_=0;glyph_table_rows_=0;
        program_=screen_program_=video_program_=vao_=0;
    }
    bool render(const DisplayList& list,std::string& error){
        if(!initialize(error)||!resize(list.width,list.height,error))return false;
        if(list.draws.size()==1){
            const auto& draw=list.draws.front();
            if(draw.texture.upload_origin==Texture::UploadOrigin::cpu_barrier&&draw.kind==Draw::copy&&
               !draw.mask.rgba&&draw.left==0&&draw.top==0&&draw.right==width_&&draw.bottom==height_&&
               draw.offset_x==0&&draw.offset_y==0&&draw.samples_x.empty()&&draw.samples_y.empty()&&
               draw.texture.width==width_&&draw.texture.height==height_&&valid(draw.texture)&&
               draw.anti>=0&&draw.anti<=255){
                // The CPU already composed every texel. Preserve RGBA directly
                // in the display target instead of caching a one-use source.
                if(copied_identity_!=draw.texture.identity){
                    copied_identity_=0;
                    upload_target(*draw.texture.rgba);
                    if(!error_check(error,"upload composed frame"))return false;
                    copied_identity_=draw.texture.identity;
                    record_upload(draw.texture.rgba->size(),draw.texture.upload_origin);
                }
                ++frames;return true;
            }
        }
        copied_identity_=0;
        std::set<uint64_t> pinned;size_t required=0;
        for(const auto& draw:list.draws){for(const auto* texture:{&draw.texture,&draw.mask}){
            if(texture==&draw.mask&&!texture->rgba)continue;
            if(!valid(*texture)){error="invalid integer source snapshot";return false;}
            if(pinned.insert(texture->identity).second)required+=texture->rgba->size();
        }}
        if(required>budget){error="integer frame exceeds resident budget";return false;}
        for(const auto& draw:list.draws){if(!resident(draw.texture,pinned,error))return false;
            if(draw.mask.rgba&&!resident(draw.mask,pinned,error))return false;}
        TimedScope timing{offscreen_ns};
        state();glViewport(0,0,width_,height_);
        const GLuint clear[4]={uint8_t(list.clear),uint8_t(list.clear>>8),uint8_t(list.clear>>16),255};
        for(int n=0;n<2;++n){glBindFramebuffer(GL_FRAMEBUFFER,fbos_[n]);glClearBufferuiv(GL_COLOR,0,clear);}
        glUseProgram(program_);glUniform1i(u_.previous,0);glUniform1i(u_.source,1);glUniform1i(u_.mask,2);glUniform1i(u_.xmap,3);glUniform1i(u_.ymap,4);
        bind(targets_[0],0);bind(maps_[0],3);bind(maps_[1],4);
        // Reorder only disjoint glyph rectangles. Every intersecting pair keeps
        // its original order, including the eight rounded integer blends of
        // each outline. Independent characters can share one framebuffer copy.
        std::vector<std::vector<size_t>> batches;
        for(size_t begin=0;begin<list.draws.size();){
            const auto glyph=[](const Draw& d){return d.kind==Draw::glyph_foreground||d.kind==Draw::glyph_outline;};
            if(!glyph(list.draws[begin])){batches.push_back({begin++});continue;}
            size_t end=begin;while(end<list.draws.size()&&glyph(list.draws[end])&&end-begin<2048)++end;
            std::vector<size_t> levels(end-begin);const auto base=batches.size();
            for(size_t i=begin;i<end;++i){
                size_t level=0;const auto& a=list.draws[i];
                for(size_t j=begin;j<i;++j){const auto& b=list.draws[j];
                    if(a.left<b.right&&b.left<a.right&&a.top<b.bottom&&b.top<a.bottom)
                        level=std::max(level,levels[j-begin]+1);
                }
                levels[i-begin]=level;
                if(batches.size()<=base+level)batches.resize(base+level+1);
                batches[base+level].push_back(i);
            }
            begin=end;
        }
        for(const auto& batch:batches){
          int left=width_,top=height_,right=0,bottom=0;
          glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbos_[1]);glEnable(GL_SCISSOR_TEST);
          for(const auto index:batch){const auto& draw=list.draws[index];
            if(draw.right<=draw.left||draw.bottom<=draw.top)continue;
            if(draw.left<0||draw.top<0||draw.right>width_||draw.bottom>height_||draw.anti<0||draw.anti>255){error="integer draw bounds invalid";return false;}
            const bool mapped=!draw.samples_x.empty();
            if(mapped&&(draw.samples_x.size()!=size_t(width_)||draw.samples_y.size()!=size_t(height_))){error="integer sample table dimensions invalid";return false;}
            auto& source=entries_.at(draw.texture.identity);source.used=++clock_;
            if(draw.kind==Draw::glyph_batch){
                if(!draw_glyph_batch(draw,source.name,error))return false;
            }else{
            bind(source.name,1);
            if(draw.mask.rgba){auto& mask=entries_.at(draw.mask.identity);mask.used=++clock_;bind(mask.name,2);}
            else bind(source.name,2);
            if(mapped){bind(maps_[0],3);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width_,1,GL_RED_INTEGER,GL_INT,draw.samples_x.data());
                bind(maps_[1],4);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,height_,1,GL_RED_INTEGER,GL_INT,draw.samples_y.data());
                sample_uploaded_bytes+=uint64_t(width_+height_)*sizeof(int32_t);}
            glUniform4i(u_.bounds,draw.left,draw.top,draw.right,draw.bottom);glUniform2i(u_.offset,draw.offset_x,draw.offset_y);
            glUniform1i(u_.mapped,mapped);glUniform1i(u_.hasmask,draw.mask.rgba!=nullptr);glUniform1i(u_.alpha,draw.source_alpha);glUniform1i(u_.effective,draw.effective_alpha);
            glUniform1i(u_.kind,draw.kind);glUniform1i(u_.mode,draw.mode);glUniform1i(u_.anti,draw.anti);
            if(draw.kind==Draw::modulated)glUniform4ui(u_.color,uint8_t(draw.color>>8),uint8_t(draw.color>>16),uint8_t(draw.color>>24),uint8_t(draw.color));
            else glUniform4ui(u_.color,uint8_t(draw.color),uint8_t(draw.color>>8),uint8_t(draw.color>>16),uint8_t(draw.color>>24));
            glScissor(draw.left,draw.top,draw.right-draw.left,draw.bottom-draw.top);
            glDrawArrays(GL_TRIANGLES,0,3);
            }
            left=std::min(left,draw.left);top=std::min(top,draw.top);
            right=std::max(right,draw.right);bottom=std::max(bottom,draw.bottom);++draws;
          }
          if(right>left&&bottom>top){
            // The untouched pixels are identical in both targets, so copying
            // the union also preserves gaps between independent characters.
            glScissor(left,top,right-left,bottom-top);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,fbos_[1]);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbos_[0]);
            glBlitFramebuffer(left,top,right,bottom,left,top,right,bottom,GL_COLOR_BUFFER_BIT,GL_NEAREST);++blits;
          }
        }
        glDisable(GL_SCISSOR_TEST);glBindFramebuffer(GL_FRAMEBUFFER,fbos_[0]);
        if(!error_check(error,"render integer display list"))return false;++frames;return true;
    }
    bool read(std::vector<uint8_t>& bytes,std::string& error){
        if(!width_||!height_){error="no integer frame";return false;}
        bytes.resize(size_t(width_)*height_*4);glBindFramebuffer(GL_FRAMEBUFFER,fbos_[0]);glPixelStorei(GL_PACK_ALIGNMENT,1);
        glReadPixels(0,0,width_,height_,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,bytes.data());return error_check(error,"read integer oracle");
    }
    bool scene_frame(int width,int height,const std::vector<uint8_t>& bytes,std::string& error){
        if(uint64_t(width)*height*4!=bytes.size()){error="invalid CPU scene bytes";return false;}
        if(!initialize(error)||!resize(width,height,error))return false;
        copied_identity_=0;
        state();upload_target(bytes);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,fbos_[0]);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbos_[1]);
        glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        if(!error_check(error,"upload CPU scene for shared movie"))return false;
        record_upload(bytes.size(),Texture::UploadOrigin::dynamic);return true;
    }
    // The logical client remains integer; the final display conversion alone
    // normalizes RGB and forces the completed screen alpha to opaque.
    bool present(int output_width,int output_height,bool show_scene,std::string& error,const std::array<float,4>* output_view=nullptr){
        if(output_width<=0||output_height<=0){error="invalid output surface";return false;}
        state();glBindFramebuffer(GL_FRAMEBUFFER,0);glViewport(0,0,output_width,output_height);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
        if(show_scene&&width_&&height_){
            const double scale=std::min(double(output_width)/width_,double(output_height)/height_);
            const int w=std::max(1,int(width_*scale)),h=std::max(1,int(height_*scale)),x=(output_width-w)/2,y=(output_height-h)/2;
            glUseProgram(screen_program_);bind(targets_[0],0);
            glUniform1i(glGetUniformLocation(screen_program_,"pixels"),0);glUniform2i(glGetUniformLocation(screen_program_,"logicalSize"),width_,height_);
            const auto view=output_view?*output_view:std::array<float,4>{float(x),float(y),float(w),float(h)};
            glUniform4f(glGetUniformLocation(screen_program_,"viewportRect"),view[0],view[1],view[2],view[3]);glDrawArrays(GL_TRIANGLES,0,3);
        }
        return error_check(error,"present integer client");
    }
    bool overlay(GLuint texture,int source_width,int source_height,float x,float y,float width,float height,
                 int output_width,int output_height,int logical_width,int logical_height,std::string& error,
                 const std::array<float,4>* output_view=nullptr,bool top_down=false){
        if(!texture||source_width<=0||source_height<=0||logical_width<=0||logical_height<=0)return false;
        state();glBindFramebuffer(GL_FRAMEBUFFER,0);
        const double scale=std::min(double(output_width)/logical_width,double(output_height)/logical_height);
        const auto view=output_view?*output_view:std::array<float,4>{float((output_width-int(logical_width*scale))/2),float((output_height-int(logical_height*scale))/2),float(logical_width*scale),float(logical_height*scale)};
        const float xs=view[2]/logical_width,ys=view[3]/logical_height;
        const float ox=view[0]+x*xs;
        // A shared video FBO stores row zero at the video's bottom. Device
        // fragment y increases upwards too, reproducing the old readback flip.
        const float oy=view[1]+(logical_height-y-height)*ys;
        glViewport(0,0,output_width,output_height);glEnable(GL_SCISSOR_TEST);
        const int left=std::max(0,int(std::floor(ox))),bottom=std::max(0,int(std::floor(oy)));
        const int right=std::min(output_width,int(std::ceil(ox+width*xs))),top=std::min(output_height,int(std::ceil(oy+height*ys)));
        glScissor(left,bottom,std::max(0,right-left),std::max(0,top-bottom));glUseProgram(video_program_);bind(texture,0);
        glUniform1i(glGetUniformLocation(video_program_,"pixels"),0);glUniform4f(glGetUniformLocation(video_program_,"viewportRect"),ox,oy,width*xs,height*ys);
        glUniform1i(glGetUniformLocation(video_program_,"flipY"),top_down);
        glDrawArrays(GL_TRIANGLES,0,3);glDisable(GL_SCISSOR_TEST);return error_check(error,"present shared movie texture");
    }
};
}
