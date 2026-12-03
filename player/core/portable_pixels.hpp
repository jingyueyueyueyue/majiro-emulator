#pragma once
#include "majiro_image.hpp"
#include "display_list.hpp"
#include <cstdint>
#include <array>
#include <optional>
#include <functional>
#include <string>
#include <vector>
namespace majiro::pixels {
struct GlyphRaster {
    int width = 0, height = 0;
    std::vector<uint8_t> alpha;
};
struct TriangleVertex {
    float x, y, alpha;
};
struct GlyphPlacement { int slot, x, y; };
struct Host {
    std::function<Image(const std::string&, bool)> load;
    std::function<GlyphRaster(const std::string&, int, const std::vector<int>&, const std::string&, bool)> glyphs;
    std::function<void(int, int, std::vector<uint8_t>)> present;
    std::function<void(const std::string&, int, int, const std::vector<uint8_t>&)> png;
    std::function<std::string(const std::string&)> platform;
    // Optional screen sink with a retained CPU frame. Return false if an
    // equivalent frame is already displayed. A forced submission must publish.
    std::function<bool(int, int, const std::vector<uint8_t>&, bool comparable)> present_frame;
    std::function<bool(const majiro::render::DisplayList&)> display_list;
    // Optional ownership transfer for disposable composition scratch only.
    // The host may swap the vector with a reusable buffer before returning.
    std::function<bool(int, int, std::vector<uint8_t>&, bool comparable)> present_owned_frame;
};
void install(Host callbacks);
std::string command(const std::string& request);
// Synchronous CPU command path; operands remain owned by the caller.
std::string command_typed(const std::string& operation,const int64_t* values,size_t count);
// Raster time spent inside page composition, excluding image I/O and export.
uint64_t compose_us();
void reset_perf();
// Draw the original nine passes directly, without serializing each glyph.
void glyph9_batch(int destination,int white,int black,const GlyphPlacement* glyphs,
    size_t count,uint32_t color,int alpha,int scale);
void display_lists(bool enabled);
std::vector<uint32_t> rgba_texture(int page,int width,int height);
void fill_triangle_fan(int destination,int scale,TriangleVertex center,
    const std::array<TriangleVertex,9>& ring,uint32_t color);
std::optional<std::array<float,2>> projected_quad(int destination,const std::vector<uint32_t>& texture,
    int width,int height,const std::array<float,12>& points,uint32_t color,
    int left,int top,int right,int bottom,int scale);
}
