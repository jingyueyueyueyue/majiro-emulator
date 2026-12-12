#pragma once
#include "display_list.hpp"
#include <GLES3/gl3.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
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
    std::vector<std::array<Texture,2>> previous_textures_;
    std::vector<uint8_t> target_snapshot_;
    static constexpr size_t previous_texture_budget=24u*1024*1024;
    const bool partial_uploads_;
    GLuint program_=0,screen_program_=0,video_program_=0,vao_=0;
    GLuint targets_[2]{},fbos_[2]{},maps_[2]{};
    GLuint glyph_program_=0,glyph_table_=0;
    int glyph_table_rows_=0;
    static constexpr int glyph_tile_size=16,glyph_table_width=256;
    using GlyphRecord=std::array<GLint,4>;
    std::vector<GlyphRecord> glyph_records_;
    std::vector<GLint> glyph_tile_counts_;
    std::array<std::vector<int32_t>,2> sample_cache_;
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
    struct ScreenUniforms { GLint pixels,logical,viewport; } screen_u_{};
    struct VideoUniforms { GLint pixels,viewport,flip; } video_u_{};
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
 if(!mapped&&textureSize(sourcePixels,0)==ivec2(1))q=ivec2(0);
 if(q.x<0||q.y<0)return;
 uvec4 s=texelFetch(sourcePixels,q,0);
 ivec2 maskPoint=textureSize(maskPixels,0)==ivec2(1)?ivec2(0):q;
 uint a=hasMask?255u-texelFetch(maskPixels,maskPoint,0).r:s.a;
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
        targets_[0]=targets_[1]=fbos_[0]=fbos_[1]=maps_[0]=maps_[1]=0;width_=height_=0;copied_identity_=0;
        forget_target_snapshot();
        sample_cache_[0].clear();sample_cache_[1].clear();}
    static bool valid(const Texture& texture){return texture.identity&&texture.rgba&&texture.width>0&&texture.height>0&&
        uint64_t(texture.width)*texture.height*4==texture.rgba->size();}
    static bool partial_upload_default(){
        const char* setting=std::getenv("MAJIRO_GPU_PARTIAL_UPLOAD");
        return !setting||std::strcmp(setting,"0")!=0;
    }
    static bool dynamic_source(const Texture& texture){
        return texture.source_page>0&&texture.upload_origin!=Texture::UploadOrigin::asset;
    }
    struct UploadRegion { int x,y,width,height; };
    static void trim_region(UploadRegion& region,int width,const std::vector<uint8_t>& current,
                            const std::vector<uint8_t>& previous){
        const auto differs=[&](int y,int start,int count){
            const auto offset=(size_t(y)*width+region.x+start)*4;
            return std::memcmp(current.data()+offset,previous.data()+offset,size_t(count)*4)!=0;
        };
        while(!differs(region.y,0,region.width)){++region.y;--region.height;}
        while(!differs(region.y+region.height-1,0,region.width))--region.height;
        int left=region.width,right=0;
        for(int y=region.y;y<region.y+region.height&&(left>0||right<region.width);++y){
            if(left>0&&differs(y,0,left)){
                int low=0,high=left;
                while(low+1<high){
                    const int middle=(low+high)/2;
                    if(differs(y,low,middle-low))high=middle;
                    else low=middle;
                }
                left=low;
            }
            if(right<region.width&&differs(y,right,region.width-right)){
                int low=right,high=region.width;
                while(low+1<high){
                    const int middle=(low+high)/2;
                    if(differs(y,middle,high-middle))low=middle;
                    else high=middle;
                }
                right=high;
            }
        }
        region.x+=left;region.width=right-left;
    }
    static std::vector<UploadRegion> changed_regions(int width,int height,const std::vector<uint8_t>& current,
                                                      const std::vector<uint8_t>& before){
        if(current.data()==before.data())return {};
        const auto stride=size_t(width)*4;
        constexpr size_t region_limit=48,missing=~size_t(0);
        // Use larger tiles for fragmented damage to bound the GL call count.
        // Uniformly changed tiles merge into one full-width upload.
        for(int tile_width=64,tile_height=32;;tile_width*=2,tile_height*=2){
            const int columns=(width+tile_width-1)/tile_width;
            std::vector<UploadRegion> regions;
            std::vector<size_t> preceding(columns,missing),band(columns,missing);
            for(int y=0;y<height&&regions.size()<=region_limit;y+=tile_height){
                const int rows=std::min(tile_height,height-y);
                // Most dialogue frames change only a few rows. Compare each
                // clean band once instead of rescanning it tile by tile.
                const size_t offset=size_t(y)*stride;
                if(std::memcmp(current.data()+offset,before.data()+offset,stride*rows)==0){
                    std::fill(preceding.begin(),preceding.end(),missing);
                    continue;
                }
                const auto changed=[&](int column){
                    const int x=column*tile_width;
                    // Full-screen effects usually change the first pixel of
                    // every tile. A fixed-size comparison avoids a library
                    // call per tile in this case.
                    const auto first=offset+size_t(x)*4;
                    if(std::memcmp(current.data()+first,before.data()+first,4)!=0)return true;
                    const auto bytes=size_t(std::min(tile_width,width-x))*4;
                    for(int row=0;row<rows;++row){
                        const auto at=first+size_t(row)*stride;
                        if(std::memcmp(current.data()+at,before.data()+at,bytes)!=0)return true;
                    }
                    return false;
                };
                std::fill(band.begin(),band.end(),missing);
                for(int column=0;column<columns;){
                    if(!changed(column)){++column;continue;}
                    const int start=column++;
                    while(column<columns&&changed(column))++column;
                    const int x=start*tile_width;
                    const int span=std::min(width,column*tile_width)-x;
                    const auto prior=preceding[start];
                    if(prior!=missing&&regions[prior].width==span){
                        regions[prior].height+=rows;
                        band[start]=prior;
                    }else{
                        band[start]=regions.size();
                        regions.push_back({x,y,span,rows});
                    }
                    // The scan stopped at a known clean tile or the right edge.
                    if(column<columns)++column;
                }
                preceding.swap(band);
            }
            if(regions.size()<=region_limit){
                for(auto& region:regions)trim_region(region,width,current,before);
                return regions;
            }
        }
    }
    bool upload_pixels(GLuint name,int unit,int width,int height,const std::vector<uint8_t>& pixels,
                       Texture::UploadOrigin origin,const std::vector<uint8_t>* previous,std::string& error,
                       std::vector<uint8_t>* mirror=nullptr){
        TimedScope timing{upload_ns};
        const auto regions=previous?changed_regions(width,height,pixels,*previous):
            std::vector<UploadRegion>{{0,0,width,height}};
        if(regions.empty()){++unchanged_texture_versions;return true;}
        bind(name,unit);
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH,width);
        size_t bytes=0;
        for(const auto& region:regions){
            const auto offset=(size_t(region.y)*width+region.x)*4;
            glTexSubImage2D(GL_TEXTURE_2D,0,region.x,region.y,region.width,region.height,
                GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,pixels.data()+offset);
            bytes+=size_t(region.width)*region.height*4;
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        if(!error_check(error,"upload integer texture"))return false;
        record_upload(bytes,origin);
        if(bytes==pixels.size()){
            ++full_texture_uploads;
            if(mirror)mirror->assign(pixels.begin(),pixels.end());
        }
        else{
            ++partial_texture_uploads;
            partial_upload_regions+=regions.size();
            partial_upload_bytes+=bytes;
            if(mirror)for(const auto& region:regions)for(int row=0;row<region.height;++row){
                const auto offset=(size_t(region.y+row)*width+region.x)*4;
                std::memcpy(mirror->data()+offset,pixels.data()+offset,size_t(region.width)*4);
            }
        }
        return true;
    }
    void remember_textures(const DisplayList& list){
        previous_textures_.clear();
        if(!partial_uploads_)return;
        previous_textures_.resize(list.draws.size());
        std::set<uint64_t> retained;
        size_t bytes=0;
        for(size_t index=0;index<list.draws.size();++index){
            const auto& draw=list.draws[index];
            auto& slots=previous_textures_[index];
            const Texture* sources[]={&draw.texture,&draw.mask};
            for(size_t plane=0;plane<2;++plane){
                const auto& texture=*sources[plane];
                if(!dynamic_source(texture))continue;
                if(!retained.count(texture.identity)){
                    if(texture.rgba->size()>previous_texture_budget-bytes)continue;
                    bytes+=texture.rgba->size();
                    retained.insert(texture.identity);
                }
                slots[plane]=texture;
            }
        }
    }
    bool resident(const Texture& texture,const std::set<uint64_t>& pinned,const Texture* previous,std::string& error){
        if(entries_.count(texture.identity))return true;
        if(!valid(texture)||texture.width>max_texture_||texture.height>max_texture_){error="integer texture dimensions invalid";return false;}
        if(previous){
            auto old=entries_.find(previous->identity);
            if(old!=entries_.end()){
                if(!upload_pixels(old->second.name,1,texture.width,texture.height,*texture.rgba,
                                  texture.upload_origin,previous->rgba.get(),error)){
                    bytes_-=old->second.bytes;
                    glDeleteTextures(1,&old->second.name);entries_.erase(old);
                    return false;
                }
                auto reused=entries_.extract(old);reused.key()=texture.identity;
                reused.mapped().used=++clock_;entries_.insert(std::move(reused));
                return true;
            }
        }
        while(bytes_+texture.rgba->size()>budget){
            auto victim=entries_.end();for(auto it=entries_.begin();it!=entries_.end();++it)
                if(!pinned.count(it->first)&&(victim==entries_.end()||it->second.used<victim->second.used))victim=it;
            if(victim==entries_.end()){error="integer resident texture budget exhausted";return false;}
            glDeleteTextures(1,&victim->second.name);bytes_-=victim->second.bytes;entries_.erase(victim);++evictions;
        }
        GLuint name=0;glGenTextures(1,&name);bind(name,1);parameters();
        glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8UI,texture.width,texture.height);
        if(!upload_pixels(name,1,texture.width,texture.height,*texture.rgba,texture.upload_origin,nullptr,error)){
            glDeleteTextures(1,&name);return false;
        }
        entries_.emplace(texture.identity,Entry{name,texture.rgba->size(),++clock_});bytes_+=texture.rgba->size();
        return true;
    }
    void state(){glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glBindVertexArray(vao_);}
    void forget_target_snapshot(){std::vector<uint8_t>().swap(target_snapshot_);}
    bool upload_target(const std::vector<uint8_t>& bytes,Texture::UploadOrigin origin,std::string& error){
        // The texture predecessor budget belongs to the active presentation path.
        previous_textures_.clear();
        auto* mirror=partial_uploads_&&bytes.size()<=previous_texture_budget?&target_snapshot_:nullptr;
        const auto* previous=mirror&&mirror->size()==bytes.size()?mirror:nullptr;
        if(upload_pixels(targets_[0],0,width_,height_,bytes,origin,previous,error,mirror))return true;
        forget_target_snapshot();return false;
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
    uint64_t uploads=0,uploaded_bytes=0,sample_uploaded_bytes=0,sample_uploads=0,sample_cache_hits=0;
    uint64_t full_texture_uploads=0,partial_texture_uploads=0,unchanged_texture_versions=0;
    uint64_t partial_upload_regions=0,partial_upload_bytes=0;
    uint64_t frames=0,draws=0,evictions=0,blits=0,uniform_locations_cached=0,solid_draws=0;
    std::array<uint64_t,size_t(Texture::UploadOrigin::count)> uploads_by_origin{},bytes_by_origin{};
    uint64_t upload_ns=0,offscreen_ns=0;
    void record_upload(size_t bytes,Texture::UploadOrigin origin){
        ++uploads;uploaded_bytes+=bytes;
        ++uploads_by_origin[size_t(origin)];bytes_by_origin[size_t(origin)]+=bytes;
    }
    explicit IntegerDisplay(bool partial_uploads=partial_upload_default()):partial_uploads_(partial_uploads){}
    IntegerDisplay(const IntegerDisplay&)=delete;IntegerDisplay& operator=(const IntegerDisplay&)=delete;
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
        auto uniform=[&](const char* name){++uniform_locations_cached;return glGetUniformLocation(program_,name);};
        u_={uniform("previousPixels"),uniform("sourcePixels"),uniform("maskPixels"),uniform("xSamples"),uniform("ySamples"),
            uniform("bounds"),uniform("offset"),uniform("mapped"),uniform("hasMask"),uniform("sourceAlpha"),uniform("effectiveAlpha"),
            uniform("kind"),uniform("mode"),uniform("anti"),uniform("color")};
        auto screen_uniform=[&](const char* name){++uniform_locations_cached;return glGetUniformLocation(screen_program_,name);};
        screen_u_={screen_uniform("pixels"),screen_uniform("logicalSize"),screen_uniform("viewportRect")};
        auto video_uniform=[&](const char* name){++uniform_locations_cached;return glGetUniformLocation(video_program_,name);};
        video_u_={video_uniform("pixels"),video_uniform("viewportRect"),video_uniform("flipY")};
        return error_check(error,"initialize integer display");
    }
    void invalidate(){
        for(auto& entry:entries_)glDeleteTextures(1,&entry.second.name);entries_.clear();previous_textures_.clear();bytes_=0;release_targets();
    }
    // EGL_CONTEXT_LOST can prevent making the old context current. Forget
    // its names without issuing GL calls into SDL's unrelated current state.
    void abandon(){entries_.clear();previous_textures_.clear();forget_target_snapshot();bytes_=0;width_=height_=max_texture_=0;copied_identity_=0;
        program_=screen_program_=video_program_=vao_=0;
        glyph_program_=glyph_table_=0;glyph_table_rows_=0;sample_cache_[0].clear();sample_cache_[1].clear();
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
                    if(!upload_target(*draw.texture.rgba,draw.texture.upload_origin,error))return false;
                    copied_identity_=draw.texture.identity;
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
        std::map<int,const Texture*> preceding_pages;
        for(const auto& planes:previous_textures_)for(const auto& previous:planes)
            if(previous.rgba&&!pinned.count(previous.identity)&&entries_.count(previous.identity))
                preceding_pages.try_emplace(previous.source_page,&previous);
        const auto predecessor=[&](const Texture& texture,size_t draw,size_t plane)->const Texture*{
            if(!partial_uploads_||!dynamic_source(texture))return nullptr;
            const auto matches=[&](const Texture& previous){
                return previous.width==texture.width&&previous.height==texture.height&&
                    !pinned.count(previous.identity)&&entries_.count(previous.identity);
            };
            if(auto entry=preceding_pages.find(texture.source_page);entry!=preceding_pages.end()&&matches(*entry->second))
                return entry->second;
            // Scripts can replace a page handle every frame. The preceding
            // draw slot remains a valid basis when its actual bytes are compared.
            if(draw<previous_textures_.size()){
                const auto& previous=previous_textures_[draw][plane];
                if(matches(previous))return &previous;
            }
            return nullptr;
        };
        for(size_t index=0;index<list.draws.size();++index){
            const auto& draw=list.draws[index];
            if(!resident(draw.texture,pinned,predecessor(draw.texture,index,0),error))return false;
            if(draw.mask.rgba&&!resident(draw.mask,pinned,predecessor(draw.mask,index,1),error))return false;
        }
        TimedScope timing{offscreen_ns};
        forget_target_snapshot();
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
            const bool solid=[&]{
                if(draw.texture.width!=1||draw.texture.height!=1)return false;
                if(draw.samples_x.empty()&&draw.samples_y.empty())return true;
                if(draw.samples_x.size()!=size_t(width_)||draw.samples_y.size()!=size_t(height_))return false;
                for(int x=draw.left;x<draw.right;++x)if(draw.samples_x[size_t(x)]!=0)return false;
                for(int y=draw.top;y<draw.bottom;++y)if(draw.samples_y[size_t(y)]!=0)return false;
                return true;
            }();
            if(solid)++solid_draws;
            const bool mapped=!solid&&(!draw.samples_x.empty()||!draw.samples_y.empty());
            if(mapped&&(draw.samples_x.size()!=size_t(width_)||draw.samples_y.size()!=size_t(height_))){error="integer sample table dimensions invalid";return false;}
            auto& source=entries_.at(draw.texture.identity);source.used=++clock_;
            if(draw.kind==Draw::glyph_batch){
                if(!draw_glyph_batch(draw,source.name,error))return false;
            }else{
            bind(source.name,1);
            if(draw.mask.rgba){auto& mask=entries_.at(draw.mask.identity);mask.used=++clock_;bind(mask.name,2);}
            else bind(source.name,2);
            if(mapped){
                if(sample_cache_[0]!=draw.samples_x){
                    bind(maps_[0],3);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width_,1,GL_RED_INTEGER,GL_INT,draw.samples_x.data());
                    sample_cache_[0]=draw.samples_x;sample_uploaded_bytes+=uint64_t(width_)*sizeof(int32_t);++sample_uploads;
                }else ++sample_cache_hits;
                if(sample_cache_[1]!=draw.samples_y){
                    bind(maps_[1],4);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,height_,1,GL_RED_INTEGER,GL_INT,draw.samples_y.data());
                    sample_cache_[1]=draw.samples_y;sample_uploaded_bytes+=uint64_t(height_)*sizeof(int32_t);++sample_uploads;
                }else ++sample_cache_hits;
            }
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
            // Both targets started equal and every preceding batch was
            // mirrored. The last draw target already contains the whole
            // client, including gaps and untouched borders. Keep its FBO
            // and texture together for present, capture and CPU uploads.
            if(&batch==&batches.back()){
                std::swap(fbos_[0],fbos_[1]);
                std::swap(targets_[0],targets_[1]);
                break;
            }
            // The untouched pixels are identical in both targets, so copying
            // the union also preserves gaps between independent characters.
            glScissor(left,top,right-left,bottom-top);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,fbos_[1]);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbos_[0]);
            glBlitFramebuffer(left,top,right,bottom,left,top,right,bottom,GL_COLOR_BUFFER_BIT,GL_NEAREST);++blits;
          }
        }
        glDisable(GL_SCISSOR_TEST);glBindFramebuffer(GL_FRAMEBUFFER,fbos_[0]);
        if(!error_check(error,"render integer display list"))return false;
        remember_textures(list);++frames;return true;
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
        // Present and capture read target zero. Display-list rendering clears
        // both ping-pong targets before it starts drawing.
        return upload_target(bytes,Texture::UploadOrigin::dynamic,error);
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
            glUniform1i(screen_u_.pixels,0);glUniform2i(screen_u_.logical,width_,height_);
            const auto view=output_view?*output_view:std::array<float,4>{float(x),float(y),float(w),float(h)};
            glUniform4f(screen_u_.viewport,view[0],view[1],view[2],view[3]);glDrawArrays(GL_TRIANGLES,0,3);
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
        glUniform1i(video_u_.pixels,0);glUniform4f(video_u_.viewport,ox,oy,width*xs,height*ys);
        glUniform1i(video_u_.flip,top_down);
        glDrawArrays(GL_TRIANGLES,0,3);glDisable(GL_SCISSOR_TEST);return error_check(error,"present shared movie texture");
    }
};
}
