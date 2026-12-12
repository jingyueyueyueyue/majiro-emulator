#pragma once
#include "majiro_image.hpp"
#include "display_list.hpp"
#include "screen_view.hpp"
#include <cstdint>
#include <array>
#include <optional>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
namespace majiro::pixels {
struct GlyphRaster {
    int width = 0, height = 0;
    std::vector<uint8_t> alpha;

    // GlyphScratch appends two little-endian dimensions to the alpha plane.
    static GlyphRaster unpack(std::vector<uint8_t> bytes) {
        if (bytes.size() <= 8 || bytes.size() > 16u * 1024 * 1024 + 8)
            throw std::runtime_error("invalid glyph mask size");
        const auto pixels = bytes.size() - 8;
        auto dimension = [&](size_t at) {
            return uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8)
                | (uint32_t(bytes[at + 2]) << 16) | (uint32_t(bytes[at + 3]) << 24);
        };
        const auto width = dimension(pixels), height = dimension(pixels + 4);
        if (uint64_t(width) * height != pixels)
            throw std::runtime_error("invalid glyph mask dimensions");
        bytes.resize(pixels);
        return {int(width), int(height), std::move(bytes)};
    }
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
    // Accept an unzoomed client and return the immutable bytes retained by
    // the presentation queue. A later legacy offset may need its borders.
    majiro::screen::SharedViewSink present_shared_view;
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
