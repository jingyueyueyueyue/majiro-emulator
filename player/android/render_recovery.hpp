#pragma once
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <optional>
#include <utility>
#include "gpu_display.hpp"

namespace majiro::android_host {

inline void validate_rgba(int width, int height, const std::vector<uint8_t>& bytes) {
    if (width <= 0 || height <= 0 || uint64_t(width) * uint64_t(height) > 16u * 1024 * 1024
        || uint64_t(width) * uint64_t(height) * 4 != bytes.size())
        throw std::runtime_error("retained RGBA frame dimensions/size invalid");
}

inline std::string socket_name(const std::string& package) {
    if (package == "org.majiro.player") return "majiro-debug";
    if (package == "org.majiro.player.recovery") return "majiro-debug-recovery";
    return "majiro-debug-" + package;
}

// Caller retains CPU bytes. No extra movie-frame copy is needed.
class TextureCache {
    SDL_Texture* texture_ = nullptr;
    int width_ = 0, height_ = 0;
    bool dirty_ = true;
    // Zero regions means a pending upload must restore the entire texture.
    // Bound driver calls and storage even for fragmented CPU effects.
    std::array<SDL_Rect, 16> regions_{};
    size_t region_count_ = 0;
    void add_region(SDL_Rect area) {
        if (dirty_ && !region_count_) return;
        if (region_count_) {
            auto& previous = regions_[region_count_ - 1];
            if (previous.y + previous.h == area.y && previous.x == area.x && previous.w == area.w) {
                previous.h += area.h;
                dirty_ = true;
                return;
            }
        }
        if (region_count_ == regions_.size()) {
            int left = area.x, top = area.y, right = area.x + area.w, bottom = area.y + area.h;
            for (size_t i = 0; i < region_count_; ++i) {
                left = std::min(left, regions_[i].x); top = std::min(top, regions_[i].y);
                right = std::max(right, regions_[i].x + regions_[i].w);
                bottom = std::max(bottom, regions_[i].y + regions_[i].h);
            }
            regions_[0] = {left, top, right - left, bottom - top};
            region_count_ = 1; dirty_ = true;
            return;
        }
        regions_[region_count_++] = area;
        dirty_ = true;
    }
public:
    uint64_t uploads = 0, creations = 0, uploaded_bytes = 0;
    TextureCache() = default;
    TextureCache(const TextureCache&) = delete;
    TextureCache& operator=(const TextureCache&) = delete;
    SDL_Texture* get() const { return texture_; }
    bool dirty() const { return dirty_; }
    void consumed() { dirty_ = false; region_count_ = 0; }
    void changed() { dirty_ = true; region_count_ = 0; }
    bool changed_frame(int width, int height, const std::vector<uint8_t>& previous,
                       const std::vector<uint8_t>& next) {
        validate_rgba(width, height, next);
        if (previous.size() != next.size()) { changed(); return true; }
        // Native GLES computes its own dirty regions against the resident
        // texture. Until SDL has an updatable texture only equality matters.
        if (!texture_ || width != width_ || height != height_ || (dirty_ && !region_count_)) {
            if (previous == next) return false;
            changed();
            return true;
        }
        const size_t pitch = size_t(width) * 4;
        auto same_row = [&](int y) {
            const size_t offset = size_t(y) * pitch;
            return std::memcmp(previous.data() + offset, next.data() + offset, pitch) == 0;
        };
        // Search from the edges. A full-height change only inspects two rows.
        int top = 0, bottom = height;
        while (top < bottom && same_row(top)) ++top;
        if (top == bottom) return false;
        while (bottom > top + 1 && same_row(bottom - 1)) --bottom;
        {
            if (!dirty_) region_count_ = 0;
            // A broad effect should keep the inexpensive old band upload.
            // Inspect three rows before paying for sparse-region discovery.
            const auto span = [&](int y) {
                const auto offset = size_t(y) * pitch;
                int left = 0, right = width;
                while (left + 64 <= right && std::memcmp(previous.data() + offset + size_t(left) * 4,
                        next.data() + offset + size_t(left) * 4, 256) == 0) left += 64;
                while (left < right && std::memcmp(previous.data() + offset + size_t(left) * 4,
                        next.data() + offset + size_t(left) * 4, 4) == 0) ++left;
                while (right - 64 >= left && std::memcmp(previous.data() + offset + size_t(right - 64) * 4,
                        next.data() + offset + size_t(right - 64) * 4, 256) == 0) right -= 64;
                while (right > left && std::memcmp(previous.data() + offset + size_t(right - 1) * 4,
                        next.data() + offset + size_t(right - 1) * 4, 4) == 0) --right;
                return std::pair<int,int>{left, right};
            };
            bool broad = bottom - top >= 3;
            for (int sample = 1; broad && sample <= 3; ++sample) {
                const int y = top + (bottom - top - 1) * sample / 4;
                if (same_row(y)) { broad = false; break; }
                const auto bounds = span(y);
                broad = (bounds.second - bounds.first) * 4 >= width * 3;
            }
            if (broad) add_region({0, top, width, bottom - top});
            else {
            int prior_changed_rows = 32;
            for (int band = top; band < bottom; band += 32) {
                const int band_end = std::min(band + 32, bottom);
                // Large untouched gaps between UI panels are one bulk compare.
                // Sparse one-row effects retain the cheaper row scan instead
                // of repeatedly reading half a band to locate one pixel.
                const auto band_offset = size_t(band) * pitch;
                if (prior_changed_rows >= 8 && std::memcmp(previous.data() + band_offset,
                    next.data() + band_offset, size_t(band_end - band) * pitch) == 0) continue;
                int left = width, right = 0, first = bottom, last = top;
                int changed_rows = 0;
                for (int y = band; y < band_end; ++y) {
                    if (same_row(y)) continue;
                    ++changed_rows;
                    const auto offset = size_t(y) * pitch;
                    // Once a band has bounds, only changes outside those bounds
                    // can enlarge its upload. Bulk prefix/suffix comparisons
                    // avoid rediscovering the same glyph/sprite edge per row.
                    if (right <= left ||
                        (left && std::memcmp(previous.data() + offset, next.data() + offset, size_t(left) * 4) != 0) ||
                        (right < width && std::memcmp(previous.data() + offset + size_t(right) * 4,
                            next.data() + offset + size_t(right) * 4, size_t(width - right) * 4) != 0)) {
                        const auto bounds = span(y);
                        left = std::min(left, bounds.first); right = std::max(right, bounds.second);
                    }
                    first = std::min(first, y); last = y + 1;
                }
                prior_changed_rows = changed_rows;
                if (right > left) add_region({left, first, right - left, last - first});
                if (dirty_ && !region_count_) break;
            }
            }
        }
        return true;
    }
    void invalidate() {
        if (texture_) SDL_DestroyTexture(texture_);
        texture_ = nullptr;
        width_ = height_ = 0;
        changed();
    }
    void clear() {
        invalidate();
        uploads = creations = uploaded_bytes = 0;
    }
    bool upload(SDL_Renderer* renderer, int width, int height, const std::vector<uint8_t>& bytes,
                const char* label, std::string& error) {
        validate_rgba(width, height, bytes);
        auto failed = [&](const char* operation) {
            error = std::string(label) + ": " + operation + ": " + SDL_GetError();
            invalidate();
            return false;
        };
        if (texture_ && (width != width_ || height != height_)) invalidate();
        if (!texture_) {
            texture_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STREAMING, width, height);
            if (!texture_) return failed("SDL_CreateTexture");
            ++creations;
            if (!SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR))
                return failed("SDL_SetTextureScaleMode");
            width_ = width; height_ = height;
            changed();
        }
        if (dirty_) {
            const auto count = region_count_ ? region_count_ : 1;
            for (size_t i = 0; i < count; ++i) {
                const auto* region = region_count_ ? &regions_[i] : nullptr;
                const auto* pixels = bytes.data() + (region ? (size_t(region->y) * width + region->x) * 4 : 0);
                if (!SDL_UpdateTexture(texture_, region, pixels, width * 4))
                    return failed("SDL_UpdateTexture");
                ++uploads;
                uploaded_bytes += region ? uint64_t(region->w) * region->h * 4 : uint64_t(width) * height * 4;
            }
            dirty_ = false;
            region_count_ = 0;
        }
        return true;
    }
};

struct FrameView {
    int width = 0, height = 0;
    const std::vector<uint8_t>* rgba = nullptr;
    bool available() const { return rgba && !rgba->empty(); }
};

class Presentation {
    bool has_frame_ = false, show_scene_ = false, show_movie_ = false;
    bool scene_available_ = false, video_available_ = false;
    SDL_FRect movie_rect_{};
    std::optional<majiro::render::DisplayList> list_;
    std::vector<uint8_t> list_pixels_;
    bool list_cpu_fallback_ = false, list_on_screen_ = false;
    bool list_needs_render_ = false;
    uint64_t software_revision_ = 0;
    bool native_failed_ = false;
    bool draw_retained(SDL_Renderer* renderer){
        ++attempts;
        if(native_failed_||!resident.draw(renderer,*list_,last_error,!list_needs_render_)){
            ++failures;list_cpu_fallback_=true;return false;
        }
        list_needs_render_=false;has_frame_=true;list_on_screen_=true;++presented;return true;
    }
public:
    ResidentDisplay resident;
    bool native_available()const{return !native_failed_;}
    bool needs_redraw()const{return !has_frame_;}
    void software(){
        list_.reset();
        // materialize() produces a new vector on the next fallback. Release
        // the obsolete RGBA allocation when this scene is superseded.
        std::vector<uint8_t>().swap(list_pixels_);
        list_cpu_fallback_=false;list_on_screen_=false;list_needs_render_=false;
        ++software_revision_;
    }
    const majiro::render::DisplayList& retained_list()const{return list_.value();}
    void retain_list(majiro::render::DisplayList list){
        // The owner task already owns an immutable snapshot, including any
        // scaled sampling tables. Move it into the recovery slot intact.
        list_=std::move(list);
        std::vector<uint8_t>().swap(list_pixels_);
        list_cpu_fallback_=false;list_on_screen_=false;has_frame_=false;
        ++software_revision_;
        list_needs_render_=true;
    }
#if defined(__ANDROID__) || defined(MAJIRO_GLES3_TEST)
    // A clear-background movie can replace the scene many times without
    // sampling it. A subsequent overlay may need it before any new list.
    bool prepare_shared_scene(SDL_Renderer* renderer,std::string& error){
        if(!list_needs_render_)return true;
        if(!resident.prepare_list(renderer,*list_,error))return false;
        list_needs_render_=false;
        return true;
    }
#endif
    void fallback_list(){list_cpu_fallback_=true;list_on_screen_=false;has_frame_=false;}
    bool submit_list(SDL_Renderer* renderer,majiro::render::DisplayList list,bool reuse=false){
#if defined(__ANDROID__) || defined(MAJIRO_GLES3_TEST)
        if(reuse&&!native_failed_&&has_frame_&&list_on_screen_&&list_&&
           majiro::render::same_display_inputs(*list_,list))return true;
#else
        (void)reuse;
#endif
        // Retain CPU-owned sources before touching EGL. Recovery can rebuild
        // the exact scene even if the context has already been lost.
        retain_list(std::move(list));
        return draw_retained(renderer);
    }
    TextureCache screen, movie;
    void (*cpu_present_timing)(uint64_t elapsed_us) = nullptr;
    uint64_t attempts = 0, presented = 0, failures = 0;
    uint64_t device_resets = 0, target_resets = 0, foregrounds = 0;
    std::string last_error, last_event;

    // Called only on the SDL render thread. Never resets logical sizing/fit policy.
    bool event(Uint32 type) {
        if (type == SDL_EVENT_RENDER_DEVICE_RESET) {
            ++device_resets; last_event = "device_reset";
        } else if (type == SDL_EVENT_RENDER_TARGETS_RESET) {
            ++target_resets; last_event = "targets_reset";
        } else if (type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            ++foregrounds; last_event = "foreground";
        } else return false;
        screen.invalidate(); movie.invalidate();resident.invalidate();has_frame_=false;
        native_failed_=false;
        list_needs_render_=list_.has_value();
        list_cpu_fallback_=true;
        return true;
    }
    void reupload() { screen.changed(); movie.changed();has_frame_=false; }
    void redraw() { has_frame_ = false; }
    // Shared video draws through the same resident owner outside draw(). Its
    // successful swap replaces the prior pure-list/layout receipt.
    void external_presented() { has_frame_=false;list_on_screen_=false; }
    bool draw(SDL_Renderer* renderer, FrameView scene, FrameView video, bool show_scene,
              bool show_movie, const SDL_FRect& movie_rect) {
        if(list_&&show_scene&&!show_movie&&!list_cpu_fallback_){
            if(has_frame_&&list_on_screen_)return true;
            if(draw_retained(renderer))return true;
        }
        if(list_&&show_scene){
            if(list_pixels_.empty()){
                list_pixels_=majiro::render::materialize(*list_);
                screen.changed();
            }
            scene={list_->width,list_->height,&list_pixels_};
        }
        const bool same_layout=has_frame_&&!list_on_screen_&&show_scene_==show_scene&&show_movie_==show_movie
            &&scene_available_==scene.available()&&video_available_==video.available()
            &&(!show_movie||(movie_rect_.x==movie_rect.x&&movie_rect_.y==movie_rect.y
                &&movie_rect_.w==movie_rect.w&&movie_rect_.h==movie_rect.h));
        const auto record_swap=[&]{
            has_frame_=true;list_on_screen_=false;show_scene_=show_scene;show_movie_=show_movie;
            scene_available_=scene.available();video_available_=video.available();movie_rect_=movie_rect;
            ++presented;
        };
#if defined(__ANDROID__) || defined(MAJIRO_GLES3_TEST)
        if(!native_failed_){
            if(same_layout&&!screen.dirty()&&!movie.dirty())return true;
            ++attempts;
            const auto revision=(uint64_t(1)<<63)|software_revision_;
            if(resident.draw_cpu(renderer,scene.width,scene.height,show_scene&&scene.available()?scene.rgba:nullptr,
                revision,show_movie&&video.available()?video.rgba:nullptr,video.width,video.height,movie_rect,last_error,
                same_layout&&!movie.dirty())){
                screen.consumed();movie.consumed();record_swap();return true;
            }
            // A permanent transition to SDL after a GLES failure prevents
            // successive frames from alternating the window's swap owner.
            native_failed_=true;++failures;reupload();
        }
#endif
        ++attempts;
        const auto screen_uploads=screen.uploads,movie_uploads=movie.uploads;
        std::string error;
        auto failed = [&] {
            ++failures;
            last_error = error;
            screen.invalidate(); movie.invalidate();
            return false;
        };
        auto check = [&](bool ok, const char* operation) {
            if (!ok) error = std::string(operation) + ": " + SDL_GetError();
            return ok;
        };
        if (show_scene && scene.available()
            && !screen.upload(renderer, scene.width, scene.height, *scene.rgba, "screen", error))
            return failed();
        if (show_movie && video.available()
            && !movie.upload(renderer, video.width, video.height, *video.rgba, "movie", error))
            return failed();
        if(has_frame_&&same_layout&&screen_uploads==screen.uploads&&movie_uploads==movie.uploads)
            return true;
        if(show_scene&&scene.available()&&!check(SDL_SetTextureBlendMode(screen.get(),SDL_BLENDMODE_NONE),"screen blend"))return failed();
        if (!check(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255), "SDL_SetRenderDrawColor")
            || !check(SDL_RenderClear(renderer), "SDL_RenderClear")) return failed();
        if (show_scene && scene.available()
            && !check(SDL_RenderTexture(renderer, screen.get(), nullptr, nullptr), "SDL_RenderTexture(screen)"))
            return failed();
        if (show_movie && video.available()
            && !check(SDL_RenderTexture(renderer, movie.get(), nullptr, &movie_rect), "SDL_RenderTexture(movie)"))
            return failed();
        // Do not publish a cleared/partial frame after any preceding failure.
        const auto started_ns = cpu_present_timing ? SDL_GetTicksNS() : 0;
        const bool presented_ok = SDL_RenderPresent(renderer);
        if (cpu_present_timing) cpu_present_timing((SDL_GetTicksNS() - started_ns) / 1000);
        if (!check(presented_ok, "SDL_RenderPresent")) return failed();
        record_swap();
        return true;
    }
    void clear() {
        software();resident.invalidate();
        screen.clear(); movie.clear();
        cpu_present_timing = nullptr;
        has_frame_=false;
        native_failed_=false;software_revision_=0;
        attempts = presented = failures = device_resets = target_resets = foregrounds = 0;
        last_error.clear(); last_event.clear();
    }
};

// Full CPU-frame statistics, collected on demand/at the existing 1.5s status cadence.
// A non-black CPU frame and successful Present do not prove Android Surface visibility.
inline std::string pixel_stats(FrameView frame) {
    if (!frame.available()) return "{\"available\":false}";
    validate_rgba(frame.width, frame.height, *frame.rgba);
    const auto& bytes = *frame.rgba;
    uint64_t hash = 14695981039346656037ull;
    uint64_t nonblack = 0, visible_nonblack = 0, alpha_zero = 0, alpha_opaque = 0;
    for (size_t i = 0; i < bytes.size(); i += 4) {
        bool color = bytes[i] || bytes[i + 1] || bytes[i + 2];
        nonblack += color;
        visible_nonblack += color && bytes[i + 3];
        alpha_zero += bytes[i + 3] == 0;
        alpha_opaque += bytes[i + 3] == 255;
        for (size_t channel = 0; channel < 4; ++channel) {
            hash ^= bytes[i + channel]; hash *= 1099511628211ull;
        }
    }
    std::ostringstream out;
    out << "{\"available\":true,\"width\":" << frame.width << ",\"height\":" << frame.height
        << ",\"bytes\":" << bytes.size() << ",\"nonblack_pixels\":" << nonblack
        << ",\"visible_nonblack_pixels\":" << visible_nonblack
        << ",\"alpha_zero_pixels\":" << alpha_zero << ",\"alpha_opaque_pixels\":" << alpha_opaque
        << ",\"fnv1a64\":\"" << std::hex << std::setfill('0') << std::setw(16) << hash << "\"}";
    return out.str();
}
} // namespace majiro::android_host
