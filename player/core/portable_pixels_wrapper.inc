// Generated adapter: pixel algorithms are taken verbatim from the tested native provider.
#include "portable_pixels.hpp"
#include "screen_view.hpp"
#include "pixel_command.hpp"
#include "screen_present.hpp"
#include "page_checkpoint.hpp"
#include "pixel_blend.hpp"
#include "pixel_effects.hpp"
#include "text_shadow.hpp"
#include "psp_projected_quad.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <memory>
#include <tuple>
#include <set>
namespace majiro::pixels {
static Host host;
/*PAGE_ALGORITHMS*/

static Page load(const std::string& path, bool alpha, bool indexed = false) {
    auto image = host.load(path, alpha);
    const uint64_t pixels=uint64_t(image.width)*image.height;
    require(image.width&&image.height&&image.width<=32768&&image.height<=32768&&
            pixels<=PAGE_LIMIT/4&&image.rgba.size()==pixels*4,"invalid host image pixels");
    require(!indexed||image.indices.size()==pixels,"invalid host image indices");
    // The host already owns a complete RGBA allocation. Apply allocate()'s
    // budget and metadata defaults, then adopt it without filling a second
    // whole-page buffer that would immediately be discarded by the move.
    require(used()+pixels*4<=TOTAL_LIMIT,"page memory budget exceeded");
    Page page;page.w=int(image.width);page.h=int(image.height);page.alpha=alpha;
    for(unsigned i=0;i<256;++i)page.palette[i]=0xff000000u|i*0x010101u;
    page.rgba = std::move(image.rgba);
    if (indexed) {
        require(!image.indices.empty(), "indexed image required");
        page.depth = 8;
        for (unsigned i = 0; i < 256; ++i)
            page.palette[i] = 0xff000000u | uint32_t(image.palette[i * 3]) << 16
                | uint32_t(image.palette[i * 3 + 1]) << 8 | image.palette[i * 3 + 2];
        for (size_t i = 0; i < image.indices.size(); ++i) {
            page.rgba[i * 4] = page.rgba[i * 4 + 1] = page.rgba[i * 4 + 2] = image.indices[i];
            page.rgba[i * 4 + 3] = 255;
        }
    } else if (!alpha) for (size_t i = 3; i < page.rgba.size(); i += 4) page.rgba[i] = 255;
    touch_page(page);
    return page;
}
static void png(Page& page, const std::string& path) {
    // Native PNG export materializes the indexed display palette and the
    // independently attached reverse-alpha page. Raw storage is not RGBA
    // whenever either of those page representations is present.
    std::vector<uint8_t> rgba;
    const auto* output=&page.rgba;
    if(page.depth==8||page.antidata){
        rgba=page.rgba;
        const Page* mask=loop_mask(page);
        for(size_t at=0;at<rgba.size();at+=4){
            if(page.depth==8){
                const auto color=page.palette[page.rgba[at]];
                rgba[at]=uint8_t(color>>16);rgba[at+1]=uint8_t(color>>8);
                rgba[at+2]=uint8_t(color);rgba[at+3]=255;
            }else rgba[at+3]=alpha_at(page,mask,at/4);
        }
        output=&rgba;
    }
    if (path == "screen" && host.present_frame) host.present_frame(page.w, page.h, *output, false);
    else if (path == "screen") host.present(page.w, page.h, *output);
    else host.png(path, page.w, page.h, *output);
}
static void png_fast(int width,int height,const std::vector<uint8_t>& rgba,const std::string& path) {
    if(path=="screen"&&host.present_frame)host.present_frame(width,height,rgba,false);
    else if(path=="screen")host.present(width,height,rgba);
    else host.png(path,width,height,rgba);
}
static bool present_rgba(int width,int height,const std::vector<uint8_t>& rgba,
                         const std::string& path,bool comparable) {
    if(path=="screen"&&host.present_frame)return host.present_frame(width,height,rgba,comparable);
    if(comparable&&rgba==last_presented)return false;
    png_fast(width,height,rgba,path);
    last_presented=rgba;
    return true;
}
static bool present_rgba_owned(int width,int height,std::vector<uint8_t>& rgba,
                               const std::string& path,bool comparable) {
    if(path=="screen"&&host.present_owned_frame)
        return host.present_owned_frame(width,height,rgba,comparable);
    return present_rgba(width,height,rgba,path,comparable);
}

static void blend_text_row(uint8_t* pixels, uint8_t* mask, const uint8_t* coverage,
                           int count, const std::array<uint8_t,3>& rgb) {
    for (int i = 0; i < count; ++i) {
        const unsigned alpha = coverage[i];
        if (!alpha) continue;
        auto* pixel = pixels + i * 4;
        const unsigned inverse = 255 - alpha;
        if (mask) {
            auto* reverse = mask + i * 4;
            const unsigned retained = (255 - reverse[0]) * inverse;
            const unsigned out = alpha + (retained + 127) / 255;
            // Keep both original rounding steps. Nonzero coverage guarantees out > 0.
            for (int c = 0; c < 3; ++c) {
                pixel[c] = uint8_t((rgb[c] * alpha + (pixel[c] * retained + 127) / 255 + out / 2) / out);
                reverse[c] = uint8_t(255 - out);
            }
        } else {
            for (int c = 0; c < 3; ++c)
                pixel[c] = uint8_t((pixel[c] * inverse + rgb[c] * alpha + 127) / 255);
        }
        pixel[3] = 255;
    }
}

static void composite_text(Page& page, const GlyphRaster& raster, int64_t x, int64_t y,
                           int offset_x, int offset_y, uint32_t color,
                           const std::vector<majiro::TextShadow>& effects) {
    const int64_t width = raster.width, height = raster.height;
    // Test intersection before adding alignment to an arbitrary signed 64-bit origin.
    if (x <= -width - offset_x || x >= int64_t(page.w) - offset_x ||
        y <= -height - offset_y || y >= int64_t(page.h) - offset_y) return;
    x += offset_x;
    y += offset_y;
    auto* mask = page.antidata ? get(page.antidata).rgba.data() : nullptr;
    touch_page(page);
    if (page.antidata) touch_page(get(page.antidata));
    const auto paint = [&](const majiro::TextShadow& layer) {
        // Destination coordinates relative to the original cell. A shadow
        // can move off-page ink into view, but cannot paint outside the cell.
        const auto left = std::max({int64_t(0), -x, int64_t(layer.x)});
        const auto top = std::max({int64_t(0), -y, int64_t(layer.y)});
        const auto right = std::min({width, page.w - x, width + layer.x});
        const auto bottom = std::min({height, page.h - y, height + layer.y});
        if (left >= right || top >= bottom) return;
        const std::array<uint8_t,3> rgb{uint8_t(layer.color), uint8_t(layer.color >> 8), uint8_t(layer.color >> 16)};
        for (auto row = top; row < bottom; ++row) {
            const size_t source = size_t(row - layer.y) * raster.width + size_t(left - layer.x);
            const size_t target = (size_t(y + row) * page.w + size_t(x + left)) * 4;
            blend_text_row(page.rgba.data() + target, mask ? mask + target : nullptr,
                           raster.alpha.data() + source, int(right - left), rgb);
        }
    };
    for (const auto& effect : effects) paint(effect);
    paint({0, 0, color});
}

namespace { static void gpu_software_write(const std::string& operation,const std::string& request,
    const int64_t* typed,size_t count); }
static std::string run(const std::string& request,const int64_t* typed=nullptr,size_t typed_count=0) {
    ComposeTimer parse_timer;
    CommandInput in(request,typed,typed_count);
    std::string op;if(typed)op=request;else in>>op;
    track_graphics_revision(op,request,typed,typed_count);
    gpu_software_write(op,request,typed,typed_count);
    parse_timer.finish();
    if (op == "batch") {
        size_t offset = request.find('\n');
        require(offset != std::string::npos, "batch missing"); ++offset;
        while (offset < request.size()) {
            auto end = request.find('\n', offset); require(end != std::string::npos, "batch length missing");
            size_t length = std::stoul(request.substr(offset, end - offset)); offset = end + 1;
            require(length > 0 && length <= request.size() - offset, "batch command truncated");
            auto command = request.substr(offset, length);
            require(command.find("batch") != 0, "nested batch");
            require(run(command).rfind("OK", 0) == 0, "batch command failed");
            offset += length;
        }
        return "OK";
    }
    if (op == "reset" || op == "reset_pages") {
        pages.clear(); mask_refs.clear(); reset_presentation();
        if (op == "reset") {
            screen_view.reset();drop_saved_pages();
        }
        compose_ns = 0;
        return "OK";
    }
    if (op == "drawmode") {
        int id, mode; require(bool(in >> id >> mode), "drawmode arguments");
        auto& page = get(id); require(page.depth == 32 && mode >= 0 && mode <= 4, "invalid drawmode");
        page.drawmode = mode; touch_page(page); return "OK";
    }
    if (op == "session") return "OK portable_" + std::to_string(++frame_session);
    if (op == "fontfile" || op == "font_dialog" || op.rfind("save_", 0) == 0 || op == "sha256")
        return host.platform(request);
    /*BASIC_OPERATIONS*/
    if (op == "glyphs" || op == "text") {
        const bool boxed = op == "text";
        int id, height, half, boxw = 0, boxh = 0, align = -1;
        int64_t x,y;
        uint32_t color, shadow = 0xffffffffu;
        if (!boxed)
            require(bool(in >> id >> x >> y >> height >> half >> color >> shadow), "glyph arguments");
        else
            require(bool(in >> id >> x >> y >> height >> half >> color >> boxw >> boxh >> align),
                    "text arguments");
        auto& page = get(id);
        require(page.depth == 32 && height > 0 && height <= 256
                && half >= (boxed ? 0 : 1) && half <= 256,
                "text page/font bounds");
        std::string face, advances, message;
        std::getline(in, face); std::getline(in, face);
        std::vector<int> dx;
        if (!boxed) {
            std::getline(in, advances);
            std::istringstream values(advances); int step;
            while (values >> step) {
                require(step >= 0 && step <= 512, "glyph advance invalid"); dx.push_back(step);
            }
        } else dx = {half, boxw, boxh, align};
        std::getline(in, message, '\0');
        auto raster = host.glyphs(face, height, dx, message, boxed);
        require(raster.width > 0 && raster.height > 0
                && raster.alpha.size() == uint64_t(raster.width) * raster.height, "invalid glyph raster");
        int offset_x = 0;
        if (boxw > 0) {
            if (align == 0) offset_x = (boxw - raster.width) / 2;
            else if (align == -2) offset_x = boxw - raster.width;
        }
        const int offset_y = boxh > 0 ? (boxh - raster.height) / 2 : 0;
        composite_text(page, raster, x, y, offset_x, offset_y, color, majiro::text_shadow(height, shadow));
        return "OK " + std::to_string(raster.width) + " " + std::to_string(raster.height);
    }
    if (op == "png") {
        int id; require(bool(in >> id), "png arguments");
        auto path=path_arg(in);invalidate_output(path);png(get(id),path);return "OK";
    }
    /*ADVANCED_OPERATIONS*/
#include "deferred_pixels.inc"
void display_lists(bool enabled){
    gpu_flush();
    if(!enabled)gpu_materialize_all_deferred_saved();
    gpu_enabled=enabled;gpu_clear_sources();gpu_glyph_atlas.reset();
}
void install(Host callbacks) {
    gpu_pages.clear();gpu_readers.clear();gpu_clear_sources();gpu_upload_origins.clear();
    gpu_glyph_atlas.reset();gpu_enabled=false;
    deferred_saved_pages.clear();staged_deferred_saved_pages.reset();
    shared_view_sink=std::move(callbacks.present_shared_view);
    host = std::move(callbacks); pages.clear();checkpoint_pages.clear();checkpoint_active=false;
    saved_pages.clear();staged_saved_pages.reset();
    reset_presentation();screen_view.reset();
    compose_ns=0;
}
uint64_t compose_us(){return compose_ns/1000;}
void glyph9_batch(int destination,int white,int black,const GlyphPlacement* glyphs,
    size_t count,uint32_t color,int alpha,int scale){
    require(count<=1024&&(!count||glyphs),"glyph placement batch bounds");
    if(!count)return;
    if(gpu_glyph9_batch(destination,white,black,glyphs,count,color,alpha,scale)){
        ++graphics_revision;last_target.clear();last_composed_request.clear();last_composed_pages.clear();
        return;
    }
    gpu_prepare_raster_write(destination);
    gpu_materialize(white);
    gpu_materialize(black);
    gpu_invalidate_write(destination);
    ComposeTimer timer;++graphics_revision;
    for(size_t n=0;n<count;++n){
        const auto& glyph=glyphs[n];
        raster_glyph9(destination,white,black,glyph.slot,glyph.x,glyph.y,color,alpha,scale);
    }
    gpu_mark_cpu_barrier(destination);
}
std::vector<uint32_t> rgba_texture(int page,int width,int height){
    gpu_materialize(page);
    const auto& source=get(page);
    require(source.depth==32&&width>0&&height>0&&width<=source.w&&height<=source.h,"texture cache bounds");
    std::vector<uint32_t> result(size_t(width)*height);
    const Page* mask=loop_mask(source);
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){const auto at=(size_t(y)*source.w+x)*4;
        result[size_t(y)*width+x]=source.rgba[at]|uint32_t(source.rgba[at+1])<<8|uint32_t(source.rgba[at+2])<<16|
            uint32_t(alpha_at(source,mask,at/4))<<24;}
    return result;
}
void fill_triangle_fan(int destination,int scale,TriangleVertex center,
    const std::array<TriangleVertex,9>& ring,uint32_t color){
    require(scale>=1&&scale<=4,"triangle scale");
    gpu_prepare_raster_write(destination);
    gpu_invalidate_write(destination);
    ComposeTimer timer;
    auto& page=get(destination);
    require(page.depth==32,"triangle destination depth");
    auto* mask=page.antidata?&get(page.antidata):nullptr;
    ++graphics_revision;
    for(size_t sector=1;sector<ring.size();++sector){
        raster_triangle<true>(page,mask,scale,color,false,{center,ring[sector-1],ring[sector]});
    }
    gpu_mark_cpu_barrier(destination);
}
std::optional<std::array<float,2>> projected_quad(int destination,const std::vector<uint32_t>& texture,
    int width,int height,const std::array<float,12>& points,uint32_t color,
    int left,int top,int right,int bottom,int scale){
    gpu_prepare_write(destination);gpu_materialize(destination);gpu_invalidate_write(destination);
    ComposeTimer timer;++graphics_revision;auto& page=get(destination);touch_page(page);
    return majiro::psp::projected_quad(page.rgba,page.w,page.h,texture,width,height,points,color,left,top,right,bottom,scale);
}
void reset_perf(){compose_ns=0;}
std::string command(const std::string& request) {
    try {
        if(auto result=gpu_command(request)){
            // A GPU publication replaces the software sink even if its request
            // text matches a previous CPU frame. Never reuse that receipt.
            if(request.rfind("checkpoint_capture",0)!=0&&
               request.rfind("checkpoint_export_saved",0)!=0&&
               request.rfind("checkpoint_compare_saved",0)!=0&&
               request.rfind("checkpoint_drop_saved",0)!=0){
                ++graphics_revision;last_target.clear();last_composed_request.clear();last_composed_pages.clear();
            }
            return *result;
        }
        const auto result=run(request);gpu_prune_sources();return result;
    }
    catch (const std::exception& error) { return "ERR " + std::string(error.what()); }
}
std::string command_typed(const std::string& operation,const int64_t* values,size_t count) {
    try {
        const size_t expected=operation=="copy"?8:operation=="extcopy"?11:
            operation=="fill"||operation=="mulfill"?6:operation=="extfill"?7:0;
        require(expected&&count==expected&&values,"structured graphics arguments");
        if(gpu_enabled) {
#ifndef MAJIRO_PIXELS_DISABLE_C6
            bool software=!host.display_list||operation=="mulfill";
            auto handle=[&](size_t index){
                return values[index]>=std::numeric_limits<int>::min()&&
                    values[index]<=std::numeric_limits<int>::max()?int(values[index]):0;
            };
            if(!software&&(operation=="fill"||operation=="extfill")&&values[3]>0&&values[4]>0){
                if(const int page=handle(0)){
                    const auto& target=get(page);software=target.depth!=32||target.antidata;
                }
            }
            if(!software&&(operation=="copy"||operation=="extcopy")){
                const int source=handle(0),dest=handle(5);
                if(source&&dest){
                    const auto& s=get(source);const auto& d=get(dest);
                    software=source==dest||s.depth!=32||d.depth!=32||d.antidata||s.antidata==dest;
                    if(operation=="extcopy")software=software||values[8]<0||values[8]>255||
                        values[9]!=4||(values[10]!=0&&values[10]!=1);
                }
            }
            if(software){
                if(host.display_list&&!gpu_pages.empty()){
                    gpu_prepare_cpu_command([&](auto& reads,auto& writes){
                        const bool copies=operation=="copy"||operation=="extcopy";
                        const int destination=handle(copies?5:0),source=copies?handle(0):0;
                        if(destination<=0||(copies&&source<=0))return false;
                        writes.push_back(destination);
                        if(copies)reads.push_back(source);
                        return true;
                    });
                }
                const auto result=run(operation,values,count);gpu_prune_sources();return result;
            }
#endif
            // GPU-eligible commands retain text for deferred replay. Known
            // software writes above consume their typed operands directly.
            std::string request=operation;
            for(size_t n=0;n<count;++n) { request+=' ';request+=std::to_string(values[n]); }
            return command(request);
        }
        return run(operation,values,count);
    } catch(const std::exception& error) { return "ERR "+std::string(error.what()); }
}
}
