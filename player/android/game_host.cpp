#include "../core/majiro_core.hpp"
#include "../core/majiro_image.hpp"
#include "../core/png_opaque.hpp"
#include "../core/image_resource.hpp"
#include "../core/lua_script.hpp"
#include "../core/portable_pixels.hpp"
#include "../core/text_resource.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "render_recovery.hpp"
#include "media_cache.hpp"
#include "media_duration.hpp"
#include "image_host_cache.hpp"
#include "lua_memory.hpp"
#include "event_wait.hpp"
#include "direct_pointer.hpp"
#include "video_shared_texture.hpp"
#include "../core/owner_executor.hpp"
#include "../core/frame_publication.hpp"
#include "../core/ordered_presenter.hpp"
#include "psp_controller.hpp"
#include "../core/psp_vtimer.hpp"
#include "../core/standard_platform_clock.hpp"
#include "../core/psp_runtime_data.hpp"
#include <optional>
#include <new>
#include <jni.h>
#include <android/log.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include "psp_ellipse_trig.hpp"
#if __has_include("psp_math.generated.hpp")
#include "psp_math.generated.hpp"
#endif
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

namespace {
bool setting_enabled(const char* name) {
    const char* value=std::getenv(name);
    return !value||std::strcmp(value,"0")!=0;
}
thread_local JNIEnv* env;
struct PresentationCollection {
    bool ordinary;
    std::vector<std::function<void()>> draws;
};
thread_local PresentationCollection* presentation_collection=nullptr;
std::unique_ptr<majiro::OwnerExecutor> logic_executor;
std::unique_ptr<majiro::android_host::EventWait> event_wait;
std::atomic<Uint32> host_event_type{0};
uint64_t submitted_sequence=0;
std::atomic<uint64_t> completed_sequence{0};
bool gpu_backend=false;
bool force_cpu_backend=false;
const bool jni_cache_enabled=setting_enabled("MAJIRO_JNI_CACHE");
const bool diagnostics_optimized=setting_enabled("MAJIRO_DIAGNOSTICS_OPTIMIZED");
const bool action_strings_optimized=setting_enabled("MAJIRO_HOST_ACTION_STRINGS");
const bool present_receipt_batched=setting_enabled("MAJIRO_PRESENT_RECEIPT_BATCH");
const bool image_asset_on_producer=setting_enabled("MAJIRO_IMAGE_ASSET_PRODUCER");
const bool image_cache_shared=setting_enabled("MAJIRO_IMAGE_CACHE_SHARE");
JavaVM* java_vm=nullptr;
jclass bridge;
jclass string_class=nullptr,throwable_class=nullptr;
jstring utf8_encoding=nullptr;
jmethodID string_ctor=nullptr,string_get_bytes=nullptr,throwable_to_string=nullptr;
std::mutex jni_method_mutex;
// build_android_probe verifies that all method names and descriptors are literals.
using MethodKey=std::pair<std::string_view,std::string_view>;
std::map<MethodKey,jmethodID> jni_methods;
std::atomic<uint64_t> jni_method_hits{0},jni_method_lookups{0},jni_class_hits{0};
std::atomic<uint64_t> host_action_strings_avoided{0},present_receipt_batches{0};
lua_State* lua;
SDL_Renderer* renderer;
majiro::android_host::Presentation presentation;
majiro::android_host::LuaMemory lua_memory;
std::optional<majiro::render::FramePublication::Reader> screen_buffer;
const std::vector<uint8_t>& screen_pixels(){
    static const std::vector<uint8_t> empty;
    return screen_buffer?screen_buffer->pixels():empty;
}
majiro::render::FramePublication frame_publication;
majiro::render::OrderedPresenter frame_presenter;
bool async_presenter=true;
bool gles3_available=false;
// Owner-only. Never retain EGL handles across a reset, even if the driver
// later recycles their numeric values.
struct BackendRestore {
    uint64_t swaps_at_reset;
    bool enable_lists;
};
std::optional<BackendRestore> backend_restore;
std::atomic<bool> movie_shared_surface{false};
int movie_shared_generation=0,movie_shared_disabled_generation=0;
uint64_t shared_movie_frames=0,shared_movie_cpu_bytes_avoided=0;
uint64_t shared_scene_revision=0;
bool shared_scene_is_cpu=true;
uint64_t shared_scene_epoch=0,shared_drawn_scene_epoch=0;
int shared_drawn_movie_generation=0,shared_drawn_movie_sequence=0;
uint64_t screen_cpu_updates=0,last_render_error_log=0;
uint64_t vm_time_us=0,present_time_us=0,jni_time_us=0,perf_frequency=0;
uint64_t tick_wall_us=0,logic_time_us=0,owner_wait_us=0;
uint64_t host_ticks=0,event_wait_us=0,event_wait_calls=0;
uint64_t display_frame_callbacks=0,display_frame_timeouts=0;
uint64_t wake_zero=0,wake_1=0,wake_2_4=0,wake_5_16=0,wake_over_16=0;
constexpr std::array<const char*,8> tick_phase_names={"poll_us","vm_us","present_us","profile_us",
    "maintenance_us","checkpoint_us","journal_us","glyph_us"};
struct TickTiming { uint64_t timestamp_us, duration_us, steps; std::array<uint64_t,8> phases{}; };
std::array<uint64_t,8> tick_phases{};
struct FrameTiming { uint64_t timestamp_us; bool black; };
struct GpuFrameTiming { uint64_t timestamp_us; std::optional<bool> black; };
constexpr size_t frame_timing_limit=16384;
constexpr size_t tick_timing_limit=65536;
std::vector<FrameTiming> changed_frames;
std::vector<GpuFrameTiming> changed_gpu_frames;
std::optional<majiro::render::DisplayList> previous_gpu_sample;
std::vector<TickTiming> tick_timings;
std::vector<uint64_t> cpu_present_durations;
std::vector<uint64_t> egl_swap_durations;
uint64_t timing_start=0, dropped_frames=0, dropped_ticks=0;
uint64_t timing_start_monotonic_us=0;
uint64_t dropped_cpu_presents=0;
uint64_t dropped_gpu_frames=0,dropped_egl_swaps=0;
bool vsync_request_ok=false;
bool capture_timings=false;
bool render_paused=false;
std::string application_id;
std::string json_string(const std::string& text);
int screen_width, screen_height;
uint64_t began, clock_adjust;
uint64_t startup_started=0;
std::string root_uri;
std::string translation_mode="original";
bool image_patches_enabled=true;
std::string runtime_text_encoding="cp932";
struct PatchLayer{std::string directory,kind,encoding;};
std::vector<PatchLayer> patch_layers;
struct Source {
    int descriptor;
    uint64_t bytes;
    majiro::Archive archive;
    std::string name;
    bool active=true;
    bool image_only=false;
    std::string scope="original";
    std::map<std::string,std::string> packaged_text_digests;
    uint64_t base_offset=0;
};
struct Entry { size_t archive; majiro::Member member; std::string name; };
std::vector<Source> sources;
std::vector<size_t> source_order;
std::map<std::string, Entry> members;
std::map<std::string,std::string> decoded_archive_names;
size_t decoded_archive_name_bytes=0;
std::set<std::string> loose_names;
std::map<std::string,std::string> text_snapshot;
std::map<std::string,std::set<std::string>> text_catalog;
std::map<std::string,std::string> archive_text_identity;
std::map<std::string,std::string> archive_text_snapshot;
std::map<std::string,std::map<std::string,bool>> packaged_png_alpha;
bool text_snapshot_ready=false;
majiro::TextSnapshotCache text_bytes;
majiro::android_host::ImageHostCache image_cache{setting_enabled("MAJIRO_IMAGE_LRU")};
size_t image_cache_budget = 64u * 1024u * 1024u;
uint64_t image_cache_hits = 0, image_cache_misses = 0, image_cache_evictions = 0;
uint64_t image_dependency_shared_loads=0,image_dependency_shared_bytes=0;
uint64_t image_cache_output_copies=0,image_cache_output_copy_bytes=0,image_unique_move_returns=0;
uint64_t image_read_us=0,image_decode_us=0,image_copy_us=0,image_patch_us=0,image_patch_hashes=0;
uint64_t image_native_png_hits=0,image_native_png_fallbacks=0,image_native_png_us=0;
uint64_t image_native_png_rgba_bytes=0,image_bridge_copy_bytes_avoided=0;
std::map<std::string,bool> png_transparency_cache;
// Only the deterministic name-to-overlay filename is memoized. Overlay bytes
// and existence remain live, so replacing a patch does not reuse old content.
std::map<std::string,std::string> image_patch_labels;
size_t image_patch_label_bytes=0;
std::vector<uint8_t> password;
bool has_password = false;
struct CachedAudio { std::string path; double duration; uint64_t bytes; };
std::map<std::string, CachedAudio> audio_cache;
int debug_socket = -1;
struct DebugClient { int descriptor; std::string command; };
std::vector<DebugClient> debug_clients;
majiro::Image movie_rgba;
int movie_page=0,movie_sequence=-1;
std::atomic<bool> movie_texture_mode{false},movie_surface_active{false};
std::atomic<bool> movie_clear_background{false};
SDL_FRect movie_rect{0,0,1280,720};
void refresh_movie_frame(bool force_cpu=false);
bool psp_display_owned();
majiro::android_host::FrameView screen_frame() {
    return {screen_width,screen_height,&screen_pixels()};
}
std::map<int, bool> key_down;
std::map<int, int> physical_keys;
majiro::psp_host::Controller psp_controller;
std::map<SDL_JoystickID,SDL_Gamepad*> psp_gamepads;
bool psp_input_focused=true;
majiro::psp_host::ControllerSample sample_psp_controller() {
    bool ready=true;
    int count=0;
    auto ids=SDL_GetGamepads(&count);
    if(!ids)ready=false;
    std::set<SDL_JoystickID> present;
    for(int index=0;index<count;++index){
        const auto id=ids[index];present.insert(id);
        if(!psp_gamepads.count(id)){
            auto pad=SDL_OpenGamepad(id);
            if(pad)psp_gamepads[id]=pad;else ready=false;
        }
    }
    SDL_free(ids);
    for(auto it=psp_gamepads.begin();it!=psp_gamepads.end();){
        if(!present.count(it->first)){SDL_CloseGamepad(it->second);it=psp_gamepads.erase(it);}
        else ++it;
    }
    std::vector<majiro::psp_host::GamepadSample> samples;
    for(const auto& entry:psp_gamepads){
        auto pad=entry.second;majiro::psp_host::GamepadSample sample;
        const std::pair<SDL_GamepadButton,uint32_t> mapping[]={
            {SDL_GAMEPAD_BUTTON_BACK,0x0001},{SDL_GAMEPAD_BUTTON_START,0x0008},
            {SDL_GAMEPAD_BUTTON_DPAD_UP,0x0010},{SDL_GAMEPAD_BUTTON_DPAD_RIGHT,0x0020},
            {SDL_GAMEPAD_BUTTON_DPAD_DOWN,0x0040},{SDL_GAMEPAD_BUTTON_DPAD_LEFT,0x0080},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,0x0100},{SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,0x0200},
            {SDL_GAMEPAD_BUTTON_NORTH,0x1000},{SDL_GAMEPAD_BUTTON_EAST,0x2000},
            {SDL_GAMEPAD_BUTTON_SOUTH,0x4000},{SDL_GAMEPAD_BUTTON_WEST,0x8000}};
        for(const auto& button:mapping)if(SDL_GetGamepadButton(pad,button.first))sample.buttons|=button.second;
        sample.x=SDL_GetGamepadAxis(pad,SDL_GAMEPAD_AXIS_LEFTX);
        sample.y=SDL_GetGamepadAxis(pad,SDL_GAMEPAD_AXIS_LEFTY);
        samples.push_back(sample);
    }
    return psp_controller.sample(key_down,samples,psp_input_focused,ready);
}
bool cursor_warp_pending=false;
SDL_Cursor* script_cursor=nullptr;
float cursor_warp_x=0,cursor_warp_y=0;
void clear_image_cache();
void schedule_presentation_with_receipt(std::function<void()> draw,std::function<void()> receipt,bool overlap);
void dispatch_presentation(std::function<void()> draw);
uint64_t elapsed_us(uint64_t began) {
    if (!perf_frequency) return 0;
    return (SDL_GetPerformanceCounter()-began)*1000000/perf_frequency;
}

void draw_startup_splash(SDL_Renderer* target) {
    int width=0,height=0;
    if(!SDL_GetRenderOutputSize(target,&width,&height)||width<=0||height<=0)return;
    SDL_SetRenderDrawColor(target,18,24,31,255);
    SDL_RenderClear(target);
    SDL_RenderPresent(target);
}

void need(bool value, const std::string& why) { if (!value) throw std::runtime_error(why); }
bool update_client_dimensions(int width,int height){
    int current_width=0,current_height=0;
    SDL_RendererLogicalPresentation mode;
    need(SDL_GetRenderLogicalPresentation(renderer,&current_width,&current_height,&mode),SDL_GetError());
    const bool disabled=mode==SDL_LOGICAL_PRESENTATION_DISABLED;
    if(disabled)mode=SDL_LOGICAL_PRESENTATION_LETTERBOX;
    if(disabled||width!=current_width||height!=current_height){
        need(SDL_SetRenderLogicalPresentation(renderer,width,height,mode),SDL_GetError());
        presentation.redraw();++shared_scene_epoch;
        return true;
    }
    return false;
}
void checked_java();
template<class T> T required_java(T value,const char* why){
    checked_java();
    if(!value)throw std::runtime_error(why);
    return value;
}
jobject global_reference(jobject value) {
    required_java(value,"Java class unavailable");
    auto global=env->NewGlobalRef(value);
    env->DeleteLocalRef(value);
    return required_java(global,"Java global reference unavailable");
}
void initialize_jni() {
    need(env->GetJavaVM(&java_vm)==JNI_OK,"Android JavaVM unavailable");
    if(!jni_cache_enabled)return;
    string_class=static_cast<jclass>(global_reference(env->FindClass("java/lang/String")));
    utf8_encoding=static_cast<jstring>(global_reference(env->NewStringUTF("UTF-8")));
    throwable_class=static_cast<jclass>(global_reference(env->FindClass("java/lang/Throwable")));
    throwable_to_string=required_java(env->GetMethodID(throwable_class,"toString","()Ljava/lang/String;"),"Throwable.toString missing");
    string_ctor=required_java(env->GetMethodID(string_class,"<init>","([BLjava/lang/String;)V"),"String constructor missing");
    string_get_bytes=required_java(env->GetMethodID(string_class,"getBytes","(Ljava/lang/String;)[B"),"String.getBytes missing");
}
void release_jni() {
    std::lock_guard lock(jni_method_mutex);
    jni_methods.clear();string_ctor=string_get_bytes=throwable_to_string=nullptr;
    if(utf8_encoding)env->DeleteGlobalRef(utf8_encoding);
    utf8_encoding=nullptr;
    if(string_class)env->DeleteGlobalRef(string_class);
    if(throwable_class)env->DeleteGlobalRef(throwable_class);
    string_class=throwable_class=nullptr;java_vm=nullptr;
}
void checked_java() {
    if(!env->ExceptionCheck())return;
    // Formatting the original exception can itself fail (including OOM).
    // Never recursively translate a secondary exception or use a null JNI handle.
    struct Failure {
        jthrowable original;
        jclass local=nullptr;
        jstring message=nullptr;
        const char* text=nullptr;
        ~Failure(){
            if(env->ExceptionCheck())env->ExceptionClear();
            if(text)env->ReleaseStringUTFChars(message,text);
            if(message)env->DeleteLocalRef(message);
            if(local)env->DeleteLocalRef(local);
            if(original)env->DeleteLocalRef(original);
        }
    } failure{env->ExceptionOccurred()};
    env->ExceptionClear();
    if(!failure.original)throw std::runtime_error("Java host error");
    auto convert=throwable_to_string;
    if(!convert){
        failure.local=env->FindClass("java/lang/Throwable");
        if(!failure.local||env->ExceptionCheck())throw std::runtime_error("Java host error");
        convert=env->GetMethodID(failure.local,"toString","()Ljava/lang/String;");
        if(!convert||env->ExceptionCheck())throw std::runtime_error("Java host error");
    }
    failure.message=static_cast<jstring>(env->CallObjectMethod(failure.original,convert));
    if(!failure.message||env->ExceptionCheck())throw std::runtime_error("Java host error");
    failure.text=env->GetStringUTFChars(failure.message,nullptr);
    if(!failure.text||env->ExceptionCheck())throw std::runtime_error("Java host error");
    throw std::runtime_error(failure.text);
}
jmethodID method(const char* name,const char* signature) {
    if(!jni_cache_enabled){
        return required_java(env->GetStaticMethodID(bridge,name,signature),name);
    }
    const MethodKey key{name,signature};
    std::lock_guard lock(jni_method_mutex);
    auto cached=jni_methods.find(key);
    if(cached!=jni_methods.end()){++jni_method_hits;return cached->second;}
    auto result=required_java(env->GetStaticMethodID(bridge,name,signature),name);
    jni_methods.emplace(key,result);++jni_method_lookups;return result;
}
template<class Bytes> jbyteArray byte_array(const Bytes& bytes) {
    static_assert(sizeof(typename Bytes::value_type)==1);
    auto value=required_java(env->NewByteArray(static_cast<jsize>(bytes.size())),"Java byte array unavailable");
    if (!bytes.empty()) env->SetByteArrayRegion(value, 0, static_cast<jsize>(bytes.size()),
                                               reinterpret_cast<const jbyte*>(bytes.data()));
    checked_java(); return value;
}
jintArray int_array(const std::vector<jint>& values){
    auto array=required_java(env->NewIntArray(values.size()),"Java int array unavailable");
    if(!values.empty()){
        env->SetIntArrayRegion(array,0,values.size(),values.data());
        if(env->ExceptionCheck()){env->DeleteLocalRef(array);checked_java();}
    }
    return array;
}
std::vector<jint> bitmap_values(jintArray array){
    if(!array)throw std::runtime_error("Android bitmap unavailable");
    const auto count=env->GetArrayLength(array);
    if(count<3||count>16*1024*1024+2){
        env->DeleteLocalRef(array);
        throw std::runtime_error("invalid Android bitmap length");
    }
    std::vector<jint> values(static_cast<size_t>(count));
    env->GetIntArrayRegion(array,0,count,values.data());
    env->DeleteLocalRef(array);checked_java();
    if(values[0]<=0||values[1]<=0||uint64_t(values[0])*values[1]!=values.size()-2)
        throw std::runtime_error("invalid Android bitmap dimensions");
    return values;
}
jstring java_string(const std::string& text) {
    // JNI consumes NUL-terminated modified UTF-8. Preserve embedded NUL,
    // non-ASCII and supplementary characters via the byte-array conversion.
    if(jni_cache_enabled&&std::all_of(text.begin(),text.end(),
            [](unsigned char c){return c>0&&c<128;}))
        return required_java(env->NewStringUTF(text.c_str()),"Java string allocation failed");
    jclass cls=string_class;
    auto ctor=string_ctor;
    if(!jni_cache_enabled){
        cls=required_java(env->FindClass("java/lang/String"),"String class unavailable");
        ctor=required_java(env->GetMethodID(cls,"<init>","([BLjava/lang/String;)V"),"String constructor missing");
    }
    else ++jni_class_hits;
    auto bytes=byte_array(text);
    auto encoding=utf8_encoding?utf8_encoding:env->NewStringUTF("UTF-8");
    auto value=encoding?static_cast<jstring>(env->NewObject(cls,ctor,bytes,encoding)):nullptr;
    env->DeleteLocalRef(bytes);
    if(!utf8_encoding)env->DeleteLocalRef(encoding);
    if(!jni_cache_enabled)env->DeleteLocalRef(cls);
    return required_java(value,"Java string allocation failed");
}
std::string native_string(jstring value) {
    if(!value)return {};
    jclass cls=string_class;
    auto get_bytes=string_get_bytes;
    if(!jni_cache_enabled){
        cls=required_java(env->FindClass("java/lang/String"),"String class unavailable");
        get_bytes=required_java(env->GetMethodID(cls,"getBytes","(Ljava/lang/String;)[B"),"String.getBytes missing");
    }
    else ++jni_class_hits;
    auto encoding=utf8_encoding?utf8_encoding:env->NewStringUTF("UTF-8");
    auto bytes=encoding?static_cast<jbyteArray>(env->CallObjectMethod(value,get_bytes,encoding)):nullptr;
    if(!utf8_encoding)env->DeleteLocalRef(encoding);
    if(!jni_cache_enabled)env->DeleteLocalRef(cls);
    required_java(bytes,"String.getBytes returned null");
    std::string result(static_cast<size_t>(env->GetArrayLength(bytes)),'\0');
    if(!result.empty())env->GetByteArrayRegion(bytes,0,result.size(),reinterpret_cast<jbyte*>(result.data()));
    env->DeleteLocalRef(bytes);
    checked_java();return result;
}
std::vector<uint8_t> native_bytes(jbyteArray bytes) {
    if (!bytes) return {};
    std::vector<uint8_t> result(static_cast<size_t>(env->GetArrayLength(bytes)));
    if (!result.empty()) env->GetByteArrayRegion(bytes, 0, result.size(), reinterpret_cast<jbyte*>(result.data()));
    checked_java(); return result;
}
std::vector<uint8_t> java_read(const std::string& path, bool asset = false, bool* found = nullptr) {
    auto name = java_string(path);
    auto bytes = static_cast<jbyteArray>(env->CallStaticObjectMethod(
        bridge, method(asset ? "asset" : "readFile", "(Ljava/lang/String;)[B"), name));
    env->DeleteLocalRef(name); checked_java();
    if (found) *found = bytes != nullptr;
    auto result = native_bytes(bytes); if (bytes) env->DeleteLocalRef(bytes); return result;
}
std::string convert(const std::vector<uint8_t>& data, const char* from, const char* to) {
    if(majiro::ascii_text_conversion(data,from,to))return {data.begin(),data.end()};
    auto bytes = byte_array(data);
    auto first = env->NewStringUTF(from), second = env->NewStringUTF(to);
    auto output = static_cast<jbyteArray>(env->CallStaticObjectMethod(
        bridge, method("convert", "([BLjava/lang/String;Ljava/lang/String;)[B"), bytes, first, second));
    env->DeleteLocalRef(bytes); env->DeleteLocalRef(first); env->DeleteLocalRef(second);
    checked_java();
    auto result = native_bytes(output); env->DeleteLocalRef(output);
    return std::string(result.begin(), result.end());
}
std::string archive_name(const std::string& raw) {
    if(std::all_of(raw.begin(),raw.end(),[](unsigned char c){return c<128;}))return raw;
    auto found=decoded_archive_names.find(raw);
    if(found!=decoded_archive_names.end())return found->second;
    auto decoded=convert(std::vector<uint8_t>(raw.begin(),raw.end()),"windows-31j","UTF-8");
    const size_t bytes=raw.size()+decoded.size()+64;
    if(decoded_archive_name_bytes+bytes<=8u*1024*1024){
        decoded_archive_names.emplace(raw,decoded);decoded_archive_name_bytes+=bytes;
    }
    return decoded;
}
std::string key(std::string name) {
    return majiro::resource_key(std::move(name));
}
std::vector<uint8_t> read_at(int descriptor, uint64_t offset, size_t size) {
    need(size <= 64u * 1024 * 1024, "resource read memory limit");
    const uint64_t limit=uint64_t(std::numeric_limits<off_t>::max());
    need(offset<=limit && size<=limit-offset, "resource read offset overflow");
    std::vector<uint8_t> result(size);
    size_t done = 0;
    while (done < size) {
        auto got = pread(descriptor, result.data() + done, size - done, static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) continue;
        need(got > 0, "game archive read failed"); done += static_cast<size_t>(got);
    }
    return result;
}
void verify_patch_member(const std::string& name,const std::vector<uint8_t>& raw);
void verify_text_resource(const std::string& name,const std::vector<uint8_t>& raw,
                          const majiro::TextSource& source,const std::string* packaged_digest=nullptr);
void push_source_script(lua_State* state,const std::string& name,const std::vector<uint8_t>& raw,const majiro::TextSource& source);
std::string decode_source(const std::vector<uint8_t>& raw,const majiro::TextSource& source);
bool read_patch(const std::string& name,const std::string& normalized,
                std::vector<uint8_t>& bytes,majiro::TextSource& source){
    source={};
    if(translation_mode!="local")return false;
    for(const auto& layer:patch_layers){
        if(layer.kind!="pinned_raw_patch"&&!majiro::text_resource_member(normalized))continue;
        if(layer.kind=="source_mjo"&&!normalized.ends_with(".mjo"))continue;
        bool found=false;auto raw=java_read(layer.directory+"/"+normalized,false,&found);
        if(!found)continue;
        source={layer.kind=="encoded_text"?layer.encoding:layer.kind,layer.directory+"/"+normalized};
        verify_text_resource(name,raw,source);
        bytes=std::move(raw);return true;
    }
    return false;
}
std::vector<uint8_t> read_member(const std::string& name,majiro::TextSource* provenance=nullptr) {
    const auto normalized=key(name);
    need(!normalized.starts_with("patches/"),"direct patch access bypasses resource mode: "+name);
    // A raw translation overlay is data, never a precompiled Lua program.
    majiro::TextSource source;std::vector<uint8_t> overlay;
    if(text_snapshot_ready&&text_bytes.get(normalized,overlay,source)){
        if(provenance)*provenance=source;
        return overlay;
    }
    if(read_patch(name,normalized,overlay,source)){
        if(majiro::text_resource_member(normalized))text_bytes.put(normalized,overlay,source);
        if(provenance)*provenance=source;
        return overlay;
    }
    const auto indexed=members.find(normalized);
    const bool indexed_only=indexed!=members.end()&&!loose_names.count(normalized);
    const std::string* packaged_digest=nullptr;
    bool loose=false;
    auto raw=indexed_only?std::vector<uint8_t>{}:java_read(name,false,&loose);
    if(loose)source={"original","loose/"+normalized};
    else{
        need(indexed!=members.end(),"resource not found: "+name);
        const auto& entry=indexed->second;const auto& owner=sources[entry.archive];
        source={owner.scope,owner.name+"/"+normalized};
        const auto digest=owner.packaged_text_digests.find(normalized);
        if(digest!=owner.packaged_text_digests.end())packaged_digest=&digest->second;
        raw=read_at(owner.descriptor,owner.base_offset+entry.member.offset,entry.member.size);
    }
    if(majiro::text_resource_member(normalized)){
        verify_text_resource(name,raw,source,packaged_digest);
        text_bytes.put(normalized,raw,source);
    }
    if(provenance)*provenance=source;
    return raw;
}
void rebuild_members(){
    text_bytes.clear();
    members.clear();
    for(auto index:source_order){
        const auto& source=sources[index];if(!source.active)continue;
        for(const auto& member:source.archive.members){
            auto name=archive_name(member.raw_name);
            if(source.image_only&&!majiro::image_archive_member(name))continue;
            members.emplace(key(name),Entry{index,member,name});
        }
    }
    clear_image_cache();png_transparency_cache.clear();audio_cache.clear();
}
std::string resource_name(const std::string& name,const std::vector<std::string>& extensions={}){
    for(size_t i=0;i<=extensions.size();++i){
        auto normalized=key(i==0?name:name+extensions[i-1]);
        if(loose_names.count(normalized))return normalized;
        auto found=members.find(normalized);if(found!=members.end())return found->second.name;
    }
    throw std::runtime_error("resource missing: "+name);
}
bool image_transparency(const std::string& name) {
    const auto cached=png_transparency_cache.find(name);
    if(cached!=png_transparency_cache.end())return cached->second;
    std::vector<uint8_t> data;
    const auto found=members.find(name);
    if(!loose_names.count(name)&&found!=members.end()) {
        const auto& entry=found->second;
        const auto& owner=sources[entry.archive];
        if(owner.scope=="original"){
            const auto archive=packaged_png_alpha.find(owner.name);
            if(archive!=packaged_png_alpha.end()){
                const auto alpha=archive->second.find(name);
                if(alpha!=archive->second.end())return alpha->second;
            }
        }
        data=read_at(owner.descriptor,owner.base_offset+entry.member.offset,std::min<size_t>(entry.member.size,33));
    }else data=read_member(name);
    if(data.size()>=29&&data[25]!=4&&data[25]!=6)data=read_member(name);
    const bool result=majiro::png_has_transparency(data);
    png_transparency_cache[name]=result;return result;
}
majiro::ImageResource image_resource(const std::string& name) {
    auto resource=majiro::resolve_page_image_resource(name,[](const auto& candidate){
        return loose_names.count(candidate)||members.count(candidate);
    });
    need(!resource.derived_mask()||image_transparency(resource.alpha_source),"PNG has no transparency mask: "+name);
    return resource;
}
template<class Bytes> std::string hash(const Bytes& bytes) {
    auto data = byte_array(bytes);
    auto result = static_cast<jstring>(env->CallStaticObjectMethod(bridge, method("hash", "([B)Ljava/lang/String;"), data));
    env->DeleteLocalRef(data); checked_java();
    auto text = native_string(result); env->DeleteLocalRef(result); return text;
}
void text_field(lua_State* state, const char* name, const std::string& value) {
    lua_pushlstring(state, value.data(), value.size()); lua_setfield(state, -2, name);
}
void number_field(lua_State* state, const char* name, double value) {
    lua_pushnumber(state, value); lua_setfield(state, -2, name);
}
std::string argument(lua_State* state, int at) {
    size_t length; auto value = luaL_checklstring(state, at, &length); return std::string(value, length);
}
std::string field(lua_State* state, int at, const char* name) {
    lua_getfield(state, at, name);
    size_t length = 0; auto value = lua_tolstring(state, -1, &length);
    std::string result = value ? std::string(value, length) : ""; lua_pop(state, 1); return result;
}
double numeric(lua_State* state, int at, const char* name, double fallback = 0) {
    lua_getfield(state, at, name);
    double value = lua_isnil(state, -1) ? fallback : lua_tonumber(state, -1);
    lua_pop(state, 1); return value;
}
bool boolean(lua_State* state, int at, const char* name) {
    lua_getfield(state, at, name); bool value = lua_toboolean(state, -1); lua_pop(state, 1); return value;
}
std::string lua_failure_message(lua_State* state){
    // Lua errors may be arbitrary values. Never invoke __tostring or raise
    // another Lua error while crossing the owner/worker exception boundary.
    const int type=lua_type(state,-1);
    if(type==LUA_TSTRING){
        size_t length=0;
        const char* text=lua_tolstring(state,-1,&length);
        if(text)return std::string(text,length);
    }
    const char* name=lua_typename(state,type);
    return std::string("Lua error (")+(name?name:"unknown")+")";
}
void check_lua(lua_State* state,int result){
    if(!result)return;
    const auto error=lua_failure_message(state);
    lua_pop(state,1);
    throw std::runtime_error(error);
}
const char* tick_status(lua_State* state){
    const char* status=lua_tostring(state,-6);
    if(status&&std::strcmp(status,"blocked")!=0)return status;
    const char* script=lua_tostring(state,-3);
    std::ostringstream message;
    message<<(status?"Majiro VM blocked":"invalid PLAYER_TICK status")
           <<" script="<<(script?script:"?")<<" steps="<<lua_tonumber(state,-5);
    lua_pop(state,6);
    throw std::runtime_error(message.str());
}
void execute(const std::string& source, const std::string& name, int returns) {
    check_lua(lua,luaL_loadbuffer(lua,source.data(),source.size(),name.c_str()));
    check_lua(lua,lua_pcall(lua,0,returns,0));
}
void verify_patch_member(const std::string& name,const std::vector<uint8_t>& raw){
    const int base=lua_gettop(lua);
    try{
        lua_getglobal(lua,"PLAYER_PATCH_METADATA");
        need(lua_istable(lua,-1),"raw translation patch metadata absent");
        lua_getfield(lua,-1,"files");
        need(lua_istable(lua,-1),"raw translation patch file hashes absent");
        lua_getfield(lua,-1,key(name).c_str());
        need(lua_isstring(lua,-1),"raw translation patch member is not pinned: "+name);
        need(argument(lua,-1)==hash(raw),"raw translation patch member hash changed: "+name);
        lua_settop(lua,base);
    }catch(...){lua_settop(lua,base);throw;}
}
void verify_text_resource(const std::string& name,const std::vector<uint8_t>& raw,
                          const majiro::TextSource& source,const std::string* packaged_digest){
    const auto digest=packaged_digest?*packaged_digest:hash(raw);
    const auto normalized=key(name);
    const auto stamp=majiro::text_resource_stamp(source,digest);
    auto expected=text_snapshot.find(normalized);
    const auto known=text_catalog.find(normalized);
    const bool verified_alternative=text_snapshot_ready&&known!=text_catalog.end()&&known->second.count(stamp);
    need((!text_snapshot_ready&&expected==text_snapshot.end())||verified_alternative||
        (expected!=text_snapshot.end()&&expected->second==stamp),
        "text resource changed during or after launch; restart required: "+normalized);
    const int base=lua_gettop(lua);
    try{
        lua_getglobal(lua,"PLAYER_VERIFY_TEXT_RESOURCE");
        need(lua_isfunction(lua,-1),"text resource validator is not initialized");
        lua_pushlstring(lua,normalized.data(),normalized.size());
        lua_pushlstring(lua,digest.data(),digest.size());
        lua_pushlstring(lua,source.scope.data(),source.scope.size());
        lua_pushlstring(lua,source.path.data(),source.path.size());
        check_lua(lua,lua_pcall(lua,4,0,0));
        lua_settop(lua,base);
        text_snapshot[normalized]=stamp;
        if(!text_snapshot_ready)text_catalog[normalized].insert(stamp);
    }catch(...){lua_settop(lua,base);throw;}
}
std::string decode_source(const std::vector<uint8_t>& raw,const majiro::TextSource& source){
    if(!source.raw_patch()){
        try{return convert(raw,source.charset(),"UTF-8");}
        catch(const std::exception&){throw std::runtime_error("invalid declared text encoding: "+source.path+" ["+source.scope+"]");}
    }
    const int base=lua_gettop(lua);
    try{
        lua_getglobal(lua,"PLAYER_DECODE_PATCH");
        need(lua_isfunction(lua,-1),"raw translation patch decoder absent");
        lua_pushlstring(lua,reinterpret_cast<const char*>(raw.data()),raw.size());
        check_lua(lua,lua_pcall(lua,1,1,0));
        need(lua_isstring(lua,-1),"raw translation patch decoder returned non-text");
        auto value=argument(lua,-1);lua_settop(lua,base);return value;
    }catch(...){lua_settop(lua,base);throw;}
}
void push_source_script(lua_State* state,const std::string& name,const std::vector<uint8_t>& raw,const majiro::TextSource& source){
    const bool patched=source.raw_patch();
    std::vector<majiro::ScriptRelocation> repairs;
    const int base=lua_gettop(state);
    const auto pinned=text_snapshot.find(key(name));
    need(pinned!=text_snapshot.end(),"script was not validated before decoding: "+name);
    const auto sha=pinned->second.substr(pinned->second.size()-64);
    if(patched){
        try{
            lua_getglobal(state,"PLAYER_PATCH_METADATA");
            need(lua_istable(state,-1),"raw translation patch metadata absent");
            lua_getfield(state,-1,"scripts");
            need(lua_istable(state,-1),"raw translation patch scripts absent");
            lua_getfield(state,-1,key(name).c_str());
            need(lua_istable(state,-1)&&field(state,-1,"sha256")==sha,
                "raw translation patch script hash changed: "+name);
            lua_getfield(state,-1,"relocations");
            need(lua_istable(state,-1),"raw translation patch relocations absent");
            const size_t count=lua_objlen(state,-1);
            need(count<=4096,"raw translation patch relocation limit");
            auto integer=[&](const char* name){
                lua_getfield(state,-1,name);
                need(lua_type(state,-1)==LUA_TNUMBER,"raw translation patch relocation is not numeric");
                double value=lua_tonumber(state,-1);
                need(value>=0&&value<=4294967295.0&&value==double(uint32_t(value)),
                    "invalid raw translation patch relocation number");
                lua_pop(state,1);return uint32_t(value);
            };
            for(size_t i=1;i<=count;++i){
                lua_rawgeti(state,-1,int(i));need(lua_istable(state,-1),"invalid patch relocation record");
                repairs.push_back({integer("offset"),integer("old_target"),integer("new_target")});
                lua_pop(state,1);
            }
            lua_settop(state,base);
        }catch(...){lua_settop(state,base);throw;}
    }
    std::vector<uint8_t> relocated;
    if(!repairs.empty()){
        try{relocated=majiro::repair_script_jumps(raw,repairs);}
        catch(const std::runtime_error& error){throw std::runtime_error(name+": "+error.what());}
    }
    const auto& data=repairs.empty()?raw:relocated;
    majiro::push_script(state,name,data,sha,[source](const auto& bytes){return decode_source(bytes,source);},repairs);
    text_field(state,"text_origin",source.scope);
    text_field(state,"text_encoding",patched?"cp932-tunnel":source.charset());
    text_field(state,"resource_path",source.path);
    if(patched){lua_pushboolean(state,1);lua_setfield(state,-2,"patch_source");}
}
std::vector<uint8_t> parse_hex(const std::string& hex) {
    need(hex.size() % 2 == 0, "invalid hex data");
    std::vector<uint8_t> result;
    for (size_t i = 0; i < hex.size(); i += 2)
        result.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return result;
}
void discover_password() {
    if (has_password) return;
    majiro::TextSource source;auto data=read_member("start.mjo",&source);
    push_source_script(lua,"start.mjo",data,source);
    lua_getfield(lua, -1, "code");
    std::string previous;
    int previous_opcode = 0;
    std::set<std::string> values;
    // Compact bytecode is userdata. Lua 5.1 raw table access would bypass
    // its checked instruction lookup and use the userdata size as a length.
    for (int i = 1; ; ++i) {
        lua_pushinteger(lua,i);lua_gettable(lua,-2);
        if(lua_isnil(lua,-1)){lua_pop(lua,1);break;}
        need(lua_istable(lua,-1),"invalid image initialization instruction");
        lua_rawgeti(lua, -1, 2); int opcode = int(lua_tonumber(lua, -1)); lua_pop(lua, 1);
        lua_rawgeti(lua, -1, 3);
        if ((opcode == 0x834 || opcode == 0x835) && lua_tonumber(lua, -1) == 0x7A7B6ED4u) {
            need(previous_opcode == 0x801, "dynamic image password requires executed setter");
            values.insert(previous);
        }
        if (opcode == 0x801) previous = argument(lua, -1);
        previous_opcode = opcode;
        lua_pop(lua, 2);
    }
    lua_pop(lua, 2);
    need(values.size() == 1, "encrypted image key is unavailable or ambiguous");
    auto raw = convert(std::vector<uint8_t>(values.begin()->begin(), values.begin()->end()), "UTF-8", "windows-31j");
    password.assign(raw.begin(), raw.end()); has_password = true;
}
int picture_key(lua_State* state){
    if(lua_isnoneornil(state,1)){
        password.clear();has_password=false;clear_image_cache();return 0;
    }
    auto text=argument(state,1);
    auto raw=convert(std::vector<uint8_t>(text.begin(),text.end()),"UTF-8","windows-31j");
    password.assign(raw.begin(),raw.end());has_password=true;
    clear_image_cache();return 0;
}
void debug(const std::string& text);
class DiagnosticQueue {
    static constexpr size_t capacity=2;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::string> queue;
    std::thread worker;
    std::function<void(const std::string&)> writer;
    bool stopping=false,started=false;
    std::atomic<bool> running{false};
public:
    std::atomic<uint64_t> written{0},dropped{0},failures{0};
    ~DiagnosticQueue(){shutdown();}
    void start(JavaVM* vm,std::function<void(const std::string&)> callback) {
        writer=std::move(callback);started=true;running=true;
        worker=std::thread([this,vm]{
            JNIEnv* worker_env=nullptr;
            bool attached=false;
            if(vm->GetEnv(reinterpret_cast<void**>(&worker_env),JNI_VERSION_1_6)!=JNI_OK) {
                if(vm->AttachCurrentThread(&worker_env,nullptr)!=JNI_OK) {
                    running=false;++failures;
                    __android_log_print(ANDROID_LOG_ERROR,"MajiroPlayer","diagnostic JNI attachment failed");
                    return;
                }
                attached=true;
            }
            env=worker_env;
            std::unique_lock lock(mutex);
            for(;;) {
                changed.wait(lock,[&]{return stopping||!queue.empty();});
                if(stopping&&queue.empty())break;
                auto text=std::move(queue.front());queue.pop_front();
                lock.unlock();
                try{writer(text);++written;}
                catch(...){++failures;__android_log_print(ANDROID_LOG_ERROR,"MajiroPlayer","diagnostic write failed");}
                lock.lock();
            }
            env=nullptr;
            if(attached)vm->DetachCurrentThread();
            running=false;
        });
    }
    bool post(const std::string& text) {
        if(!running)return false;
        std::lock_guard lock(mutex);
        if(stopping||!running)return false;
        if(queue.size()>=capacity){queue.pop_front();++dropped;}
        queue.push_back(text);changed.notify_one();return true;
    }
    size_t pending() {
        std::lock_guard lock(mutex);return queue.size();
    }
    void shutdown() {
        if(!started)return;
        {
            std::lock_guard lock(mutex);stopping=true;changed.notify_all();
        }
        if(worker.joinable())worker.join();
        started=false;running=false;
    }
};
std::unique_ptr<DiagnosticQueue> diagnostic_queue;
std::atomic<bool> last_run_written{false};
size_t image_bytes(const majiro::Image& image) {
    return image.rgba.size() + image.indices.size();
}
void clear_image_cache() {
    image_cache.clear();
}
void trim_image_cache(const std::string& protected_name) {
    image_cache_evictions+=image_cache.trim(protected_name,image_cache_budget);
}
using SharedImage=std::shared_ptr<majiro::Image>;
majiro::Image load_image(std::string name,bool with_alpha=false,std::set<std::string> active={});
SharedImage load_shared_image(std::string name,bool with_alpha=false,std::set<std::string> active={}) {
    if(name=="movie://texture"){
        need(movie_rgba.width>0&&movie_rgba.height>0&&!movie_rgba.rgba.empty(),"movie frame unavailable");
        return std::make_shared<majiro::Image>(movie_rgba);
    }
    if(name.rfind("save://",0)==0){
        auto bytes=java_read(name);auto data=byte_array(bytes);
        auto array=static_cast<jintArray>(env->CallStaticObjectMethod(bridge,method("bitmap","([B)[I"),data));
        env->DeleteLocalRef(data);checked_java();
        const auto values=bitmap_values(array);
        majiro::Image image;image.width=values[0];image.height=values[1];
        image.rgba.resize(size_t(image.width)*image.height*4);
        for(size_t i=2;i<values.size();++i){
            auto value=uint32_t(values[i]);auto at=(i-2)*4;
            image.rgba[at]=uint8_t(value>>16);image.rgba[at+1]=uint8_t(value>>8);
            image.rgba[at+2]=uint8_t(value);image.rgba[at+3]=uint8_t(value>>24);
        }
        return std::make_shared<majiro::Image>(std::move(image));
    }
    const auto resource=image_resource(name);
    if(resource.missing_page){
        debug("optional image absent; using original 1x1 page: "+name);
        return std::make_shared<majiro::Image>(majiro::missing_page_image(resource));
    }
    if(resource.derived_mask()){
        if(image_cache_shared){
            auto color=load_shared_image(resource.alpha_source,false,active);
            return std::make_shared<majiro::Image>(majiro::transparency_mask(*color));
        }
        return std::make_shared<majiro::Image>(majiro::transparency_mask(
            load_image(resource.alpha_source,false,active)));
    }
    name=resource.name;
    need(active.size()<12&&active.insert(name).second,"image base cycle or depth");
    auto finish=[&](SharedImage image)->SharedImage {
        // A normal page is independent of its companion RC8. Only
        // page_create_file_withalfa asks the host to combine that mask.
        std::string mask;
        if(!majiro::page_image_mask(name,with_alpha,
                [](const auto& candidate){return members.count(candidate)||loose_names.count(candidate);},mask))
            return image;
        if(image_cache_shared){
            auto combined=std::make_shared<majiro::Image>(*image);
            auto mask_image=load_shared_image(mask,false,active);
            ++image_dependency_shared_loads;image_dependency_shared_bytes+=image_bytes(*mask_image);
            majiro::apply_mask(*combined,*mask_image);
            return combined;
        }
        auto mask_image=load_image(mask,false,active);
        majiro::apply_mask(*image,mask_image);
        return image;
    };
    if(auto cached=image_cache.find(name)){
        ++image_cache_hits;
        if(image_cache_shared)return finish(std::move(cached));
        return finish(std::make_shared<majiro::Image>(*cached));
    }
    ++image_cache_misses;
    const auto read_began=SDL_GetPerformanceCounter();
    auto bytes=read_member(name);
    image_read_us+=elapsed_us(read_began);
    if(translation_mode=="local"&&image_patches_enabled){
        const auto patch_began=SDL_GetPerformanceCounter();
        std::string label_hash;
        const auto label=image_patch_labels.find(name);
        if(label!=image_patch_labels.end())label_hash=label->second;
        else{
            label_hash=hash(name).substr(0,20);
            ++image_patch_hashes;
            if(image_patch_labels.size()<4096&&image_patch_label_bytes+name.size()+20<=512u*1024){
                image_patch_labels.emplace(name,label_hash);image_patch_label_bytes+=name.size()+20;
            }
        }
        bool localized_image=false;
        auto replacement=java_read("patches/images/"+label_hash+".png",false,&localized_image);
        if(localized_image)bytes=std::move(replacement);
        image_patch_us+=elapsed_us(patch_began);
    }
    majiro::Image image;
    if(bytes.size()>=8&&((bytes[0]==0x89&&bytes[1]=='P')||
            (bytes[0]=='B'&&bytes[1]=='M'))){
        const auto decode_began=SDL_GetPerformanceCounter();
        auto native_png=bytes[0]==0x89?majiro::png_opaque::decode(bytes):std::nullopt;
        if(bytes[0]==0x89)image_native_png_us+=elapsed_us(decode_began);
        if(native_png){
            image=std::move(*native_png);
            ++image_native_png_hits;
            image_native_png_rgba_bytes+=image.rgba.size();
            // Encoded byte[] + Bitmap.getPixels + GetIntArrayRegion + ARGB swizzle.
            image_bridge_copy_bytes_avoided+=bytes.size()+image.rgba.size()*3+16;
            image_decode_us+=elapsed_us(decode_began);
        }else{
            if(bytes[0]==0x89)++image_native_png_fallbacks;
            auto data=byte_array(bytes);
            auto array=static_cast<jintArray>(env->CallStaticObjectMethod(bridge,method("bitmap","([B)[I"),data));
            env->DeleteLocalRef(data);checked_java();
            image_decode_us+=elapsed_us(decode_began);
            const auto copy_began=SDL_GetPerformanceCounter();
            const auto values=bitmap_values(array);
            image.width=values[0];image.height=values[1];image.rgba.resize(size_t(image.width)*image.height*4);
            for(size_t i=2;i<values.size();++i){
                auto value=uint32_t(values[i]);auto at=(i-2)*4;
                image.rgba[at]=uint8_t(value>>16);image.rgba[at+1]=uint8_t(value>>8);
                image.rgba[at+2]=uint8_t(value);image.rgba[at+3]=uint8_t(value>>24);
            }
            image_copy_us+=elapsed_us(copy_began);
        }
        const auto indices_began=SDL_GetPerformanceCounter();
        if(name.size()>=4&&name.substr(name.size()-4)==".rc8"){
            image.indices.resize(size_t(image.width)*image.height);
            for(unsigned i=0;i<256;++i)
                image.palette[i*3]=image.palette[i*3+1]=image.palette[i*3+2]=uint8_t(i);
            for(size_t i=0;i<image.indices.size();++i)image.indices[i]=image.rgba[i*4];
        }
        image_copy_us+=elapsed_us(indices_began);
    }else{
        bool encrypted=bytes.size()>=8&&bytes[4]=='T'&&bytes[5]=='S';
        if(encrypted&&!has_password)discover_password();
        image=majiro::read_image(bytes,has_password?&password:nullptr);
        if(!image.base_name.empty()){
            auto base_name=convert(std::vector<uint8_t>(image.base_name.begin(),image.base_name.end()),"windows-31j","UTF-8");
            if(image_cache_shared){
                auto base=load_shared_image(base_name,false,active);
                ++image_dependency_shared_loads;image_dependency_shared_bytes+=image_bytes(*base);
                majiro::combine_base(image,*base);
            }else{
                auto base=load_image(base_name,false,active);
                majiro::combine_base(image,base);
            }
        }
    }
    if(image_cache_shared){
        auto cached=image_cache.put(name,std::move(image));
        trim_image_cache(name);
        return finish(std::move(cached));
    }
    image_cache.put(name,image);
    trim_image_cache(name);
    return finish(std::make_shared<majiro::Image>(std::move(image)));
}
majiro::Image load_image(std::string name,bool with_alpha,std::set<std::string> active) {
    auto image=load_shared_image(std::move(name),with_alpha,std::move(active));
    if(image.use_count()==1){
        ++image_unique_move_returns;
        return std::move(*image);
    }
    ++image_cache_output_copies;image_cache_output_copy_bytes+=image_bytes(*image);
    return *image;
}

template<int (*Function)(lua_State*),bool Owner=true>
int guarded(lua_State* state) {
    try {
        if constexpr(Owner)if(logic_executor&&!logic_executor->is_owner())return logic_executor->call([&]{
            // A staged frame precedes this host action in MJO order. Publish
            // it before actions can replace the movie, resize, or reset pages.
            // Suspension can synchronously flush storage after Android has
            // detached the surface. Keep the staged frame for foreground.
            if(!render_paused)frame_presenter.drain();
            // A local protected boundary is essential: luaL_check* must never
            // longjmp from the SDL owner into the suspended producer thread.
            const int arguments=lua_gettop(state);
            lua_pushcfunction(state,(guarded<Function,false>));lua_insert(state,1);
            check_lua(state,lua_pcall(state,arguments,LUA_MULTRET,0));
            return lua_gettop(state);
        });
        if constexpr(Owner)if(!render_paused)frame_presenter.drain();
        return Function(state);
    }
    catch (const std::exception& error) { return luaL_error(state, "%s", error.what()); }
}
int asset_text(lua_State* state) {
    auto bytes = java_read(argument(state, 1), true);
    lua_pushlstring(state, reinterpret_cast<const char*>(bytes.data()), bytes.size()); return 1;
}
int game_text(lua_State* state) {
    bool found; auto bytes = java_read(argument(state, 1), false, &found);
    if (!found) lua_pushnil(state);
    else lua_pushlstring(state, reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return 1;
}
int resource_text(lua_State* state) {
    majiro::TextSource source;auto bytes=read_member(argument(state,1),&source);
    auto text=decode_source(bytes,source);
    lua_pushlstring(state, text.data(), text.size()); return 1;
}
int pin_text_resource(lua_State* state){
    read_member(argument(state,1));return 0;
}
int script_file_read(lua_State* state) {
    auto name=argument(state,1);auto path=java_string(name);
    const auto normalized=key(name);
    need(!normalized.starts_with("patches/"),"direct patch text access bypasses resource mode");
    auto data=static_cast<jbyteArray>(env->CallStaticObjectMethod(bridge,
        method("readScriptFile","(Ljava/lang/String;)[B"),path));
    env->DeleteLocalRef(path);checked_java();
    bool found=data!=nullptr;
    auto bytes=native_bytes(data);if(data)env->DeleteLocalRef(data);
    majiro::TextSource source{found?runtime_text_encoding:"original","script-output/"+name};
    if(!found){
        auto entry=members.find(normalized);
        if(entry!=members.end()||loose_names.count(normalized)){bytes=read_member(name,&source);found=true;}
        else{
            if(read_patch(name,normalized,bytes,source))found=true;
            else{
                bytes=java_read(name,false,&found);
                if(found){source={"original","loose/"+normalized};verify_text_resource(name,bytes,source);}
            }
        }
    }
    if(!found){lua_pushnil(state);return 1;}
    auto text=decode_source(bytes,source);lua_pushlstring(state,text.data(),text.size());return 1;
}
int script_file_write(lua_State* state) {
    auto name=java_string(argument(state,1));auto input=argument(state,2);
    majiro::TextSource source{runtime_text_encoding,"script-output"};
    auto raw=convert(std::vector<uint8_t>(input.begin(),input.end()),"UTF-8",source.charset());
    auto data=byte_array(raw);
    env->CallStaticVoidMethod(bridge,method("writeScriptFile","(Ljava/lang/String;[B)V"),name,data);
    env->DeleteLocalRef(name);env->DeleteLocalRef(data);checked_java();return 0;
}
int cp932(lua_State* state) {
    auto text = argument(state, 1);
    auto result = convert(std::vector<uint8_t>(text.begin(), text.end()), "UTF-8", "windows-31j");
    lua_pushlstring(state, result.data(), result.size()); return 1;
}
int decode_bytes(lua_State* state){
    auto raw=argument(state,1);
    auto text=convert(std::vector<uint8_t>(raw.begin(),raw.end()),"windows-31j","UTF-8");
    lua_pushlstring(state,text.data(),text.size());return 1;
}
int encode_text(lua_State* state){
    auto input=argument(state,1);majiro::TextSource source{argument(state,2),"VM string"};
    auto text=convert({input.begin(),input.end()},"UTF-8",source.charset());
    lua_pushlstring(state,text.data(),text.size());return 1;
}
int decode_text(lua_State* state){
    auto input=argument(state,1);majiro::TextSource source{argument(state,2),"VM bytes"};
    auto text=convert({input.begin(),input.end()},source.charset(),"UTF-8");
    lua_pushlstring(state,text.data(),text.size());return 1;
}
int set_text_identity(lua_State* state){
    auto identity=java_string(argument(state,1));runtime_text_encoding=argument(state,2);
    majiro::TextSource{runtime_text_encoding,"VM encoding"}.charset();
    env->CallStaticVoidMethod(bridge,method("textIdentity","(Ljava/lang/String;)V"),identity);
    env->DeleteLocalRef(identity);checked_java();return 0;
}
int set_image_patches(lua_State* state){
    // Older manifests without this field still support loose PNG overlays.
    image_patches_enabled=lua_toboolean(state,1)!=0;
    return 0;
}
int service(lua_State* state){
    auto action=java_string(argument(state,1)),value=java_string(argument(state,2));
    auto output=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("service","(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),action,value));
    env->DeleteLocalRef(action);env->DeleteLocalRef(value);checked_java();
    auto result=native_string(output);env->DeleteLocalRef(output);
    lua_pushlstring(state,result.data(),result.size());return 1;
}
int translation(lua_State* state){
    auto action=java_string(argument(state,1)),payload=java_string(argument(state,2));
    auto output=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("translation","(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),action,payload));
    env->DeleteLocalRef(action);env->DeleteLocalRef(payload);checked_java();
    auto result=native_string(output);if(output)env->DeleteLocalRef(output);
    lua_pushlstring(state,result.data(),result.size());return 1;
}
int text_mode(lua_State* state){
    auto mode=static_cast<jstring>(env->CallStaticObjectMethod(bridge,method("translationMode","()Ljava/lang/String;")));
    checked_java();auto current=native_string(mode);if(mode)env->DeleteLocalRef(mode);
    lua_pushlstring(state,current.data(),current.size());return 1;
}
int patch_configuration(lua_State* state){
    auto value=static_cast<jstring>(env->CallStaticObjectMethod(
        bridge,method("patchConfiguration","()Ljava/lang/String;")));checked_java();
    auto text=native_string(value);if(value)env->DeleteLocalRef(value);
    lua_pushlstring(state,text.data(),text.size());return 1;
}
int patch_resource_names(lua_State* state){
    auto rows=static_cast<jobjectArray>(env->CallStaticObjectMethod(bridge,
        method("patchResourceNames","()[Ljava/lang/String;")));required_java(rows,"patch resource names unavailable");
    lua_newtable(state);
    for(jsize i=0;i<env->GetArrayLength(rows);++i){
        auto item=static_cast<jstring>(env->GetObjectArrayElement(rows,i));auto value=native_string(item);
        env->DeleteLocalRef(item);
        lua_pushlstring(state,value.data(),value.size());lua_rawseti(state,-2,i+1);
    }
    env->DeleteLocalRef(rows);return 1;
}
int text_resource_names(lua_State* state){
    std::set<std::string> names;
    for(const auto& row:members)if(majiro::text_resource_member(row.first))names.insert(row.first);
    auto rows=static_cast<jobjectArray>(env->CallStaticObjectMethod(bridge,
        method("resourceNames","()[Ljava/lang/String;")));required_java(rows,"resource names unavailable");
    for(jsize i=0;i<env->GetArrayLength(rows);++i){
        auto item=static_cast<jstring>(env->GetObjectArrayElement(rows,i));auto name=key(native_string(item));
        env->DeleteLocalRef(item);
        loose_names.insert(name);
        if(majiro::text_resource_member(name))names.insert(name);
    }
    env->DeleteLocalRef(rows);lua_newtable(state);int index=1;
    for(const auto& name:names){lua_pushlstring(state,name.data(),name.size());lua_rawseti(state,-2,index++);}
    return 1;
}
int text_resource_pinned(lua_State* state){
    const auto name=key(argument(state,1));
    // Archive text is hashed while the source index is built. Loose files
    // take precedence over archive members and still need a direct read.
    auto pinned=archive_text_snapshot.find(name);
    lua_pushboolean(state,!loose_names.count(name)&&pinned!=archive_text_snapshot.end()&&
        pinned->second.starts_with("original\n"));
    return 1;
}
int seal_text_resources(lua_State* state){
    need(!text_snapshot.empty(),"empty text resource snapshot");
    text_snapshot_ready=true;return 0;
}
int member_names(lua_State* state) {
    lua_newtable(state); int index = 1;
    for (const auto& row : members) {
        lua_pushlstring(state, row.second.name.data(), row.second.name.size()); lua_rawseti(state, -2, index++);
    }
    auto rows=static_cast<jobjectArray>(env->CallStaticObjectMethod(bridge,
        method("resourceNames","()[Ljava/lang/String;")));required_java(rows,"resource names unavailable");
    loose_names.clear();
    for(jsize i=0;i<env->GetArrayLength(rows);++i){
        auto item=static_cast<jstring>(env->GetObjectArrayElement(rows,i));auto name=native_string(item);
        env->DeleteLocalRef(item);loose_names.insert(key(name));
        lua_pushlstring(state,name.data(),name.size());lua_rawseti(state,-2,index++);
    }
    env->DeleteLocalRef(rows);
    std::set<std::string> actual=loose_names;
    for(const auto& row:members)actual.insert(row.first);
    for(const auto& name:actual)if(name.ends_with(".png")) {
        const auto mask=name.substr(0,name.size()-4)+"_.rc8";
        if(!actual.count(mask)&&image_transparency(name)){
            lua_pushlstring(state,mask.data(),mask.size());lua_rawseti(state,-2,index++);
        }
    }
    return 1;
}
void load_packaged_png_alpha(const Source& source){
    if(source.scope!="original"||key(source.name)!="scripts.arc")return;
    for(const auto& member:source.archive.members){
        if(member.raw_name!="psp_image_alpha.bin")continue;
        need(member.size<=512u*1024,"packaged PNG alpha index exceeds its size limit");
        auto raw=read_at(source.descriptor,source.base_offset+member.offset,member.size);
        std::istringstream input(std::string(raw.begin(),raw.end()));
        std::string row;
        need(bool(std::getline(input,row))&&row=="PSP-IMAGE-ALPHA-1","invalid packaged PNG alpha header");
        while(std::getline(input,row)){
            auto first=row.find('\t'),last=row.rfind('\t');
            need(first!=std::string::npos&&last>first&&last+2==row.size()&&
                 (row.back()=='0'||row.back()=='1'),"invalid packaged PNG alpha row");
            auto archive=row.substr(0,first),name=row.substr(first+1,last-first-1);
            need(packaged_png_alpha[archive].emplace(name,row.back()=='1').second,
                 "duplicate packaged PNG alpha entry: "+name);
        }
        return;
    }
}
std::string load_packaged_text_digests(Source& source){
    if(source.scope!="original"||key(source.name)!="scripts.arc")return {};
    for(const auto& member:source.archive.members){
        if(member.raw_name!="psp_script_identity.bin")continue;
        need(member.size<=65536,"packaged script identity exceeds its size limit");
        auto raw=read_at(source.descriptor,source.base_offset+member.offset,member.size);
        std::istringstream input(std::string(raw.begin(),raw.end()));
        auto valid_digest=[](const std::string& value){
            return value.size()==64&&value.find_first_not_of("0123456789abcdef")==std::string::npos;
        };
        std::string line,identity;
        need(bool(std::getline(input,line))&&line=="PSP-SCRIPT-IDENTITY-1"&&
             bool(std::getline(input,identity))&&valid_digest(identity),"invalid packaged script identity header");
        while(std::getline(input,line)){
            const auto tab=line.find('\t');
            need(tab!=std::string::npos,"invalid packaged script identity row");
            auto name=line.substr(0,tab);
            auto digest=line.substr(tab+1);
            need(majiro::text_resource_member(name)&&valid_digest(digest)&&
                 source.packaged_text_digests.emplace(name,std::move(digest)).second,
                 "invalid packaged text member: "+name);
        }
        return identity;
    }
    return {};
}
void pin_archive_text(Source& owner){
    const auto& name=owner.name;
    const auto& scope=owner.scope;
    const auto packaged_identity=load_packaged_text_digests(owner);
    std::string identity;
    size_t packaged_rows=0;
    if(!owner.image_only)for(const auto& member:owner.archive.members){
        auto decoded=archive_name(member.raw_name);
        const auto normalized=key(decoded);
        if(!majiro::text_resource_member(normalized))continue;
        std::string digest;
        if(packaged_identity.empty()){
            digest=hash(read_at(owner.descriptor,owner.base_offset+member.offset,member.size));
            identity+=normalized+"\n"+digest+"\n";
        }else{
            auto packaged=owner.packaged_text_digests.find(normalized);
            need(packaged!=owner.packaged_text_digests.end(),"packaged script identity omits "+normalized);
            digest=packaged->second;
            ++packaged_rows;
        }
        // Source rows are registered highest-priority first. Keep the first
        // digest as the effective member while retaining every alternative in
        // text_catalog for archive checkpoint and reload validation.
        if(!archive_text_snapshot.count(normalized))
            archive_text_snapshot[normalized]=majiro::text_resource_stamp(
                majiro::TextSource{scope,name+"/"+normalized},digest);
        if(!text_snapshot_ready){
            majiro::TextSource source{scope,name+"/"+normalized};
            text_catalog[normalized].insert(majiro::text_resource_stamp(source,digest));
        }
    }
    need(packaged_rows==owner.packaged_text_digests.size(),"packaged script identity contains unexpected rows");
    archive_text_identity[key(name)]=packaged_identity.empty()
        ?hash(identity):packaged_identity;
}
int archive_control(lua_State* state){
    auto action=argument(state,1),name=key(argument(state,2));
    if(action=="release"){
        for(auto& source:sources)if(key(source.name)==name)source.active=false;
    }else if(action=="register"){
        size_t index=0;
        for(;index<sources.size();++index)if(key(sources[index].name)==name)break;
        if(index==sources.size()){
            auto path=java_string(name);
            auto scope_value=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
                method("archiveScope","(Ljava/lang/String;)Ljava/lang/String;"),path));
            checked_java();auto scope=native_string(scope_value);env->DeleteLocalRef(scope_value);
            need(scope!="blocked","archive is outside active text mode");
            auto value=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
                method("openArchive","(Ljava/lang/String;)Ljava/lang/String;"),path));
            env->DeleteLocalRef(path);checked_java();auto row=native_string(value);env->DeleteLocalRef(value);
            if(row=="ABSENT"){lua_pushinteger(state,0);return 1;}
            auto tab=row.find('\t');need(tab!=std::string::npos,"invalid dynamic archive descriptor");
            int fd=std::stoi(row.substr(0,tab));uint64_t bytes=std::stoull(row.substr(tab+1));
            const auto offset_tab=row.find('\t',tab+1);
            const uint64_t base_offset=offset_tab==std::string::npos?0:std::stoull(row.substr(offset_tab+1));
            try{
                need(bytes<=uint64_t(std::numeric_limits<off_t>::max()) &&
                    base_offset<=uint64_t(std::numeric_limits<off_t>::max())-bytes, "archive offset overflow");
                majiro::ReadAt read=[fd,base_offset](uint64_t at,uint8_t* out,size_t count){
                    auto data=read_at(fd,base_offset+at,count);std::copy(data.begin(),data.end(),out);
                };
                auto archive=majiro::read_archive(read,bytes);
                Source source{fd,bytes,std::move(archive),name,true,scope=="images",scope,{},base_offset};
                pin_archive_text(source);
                sources.push_back(std::move(source));
            }catch(...){close(fd);throw;}
        }
        sources[index].active=true;
        source_order.erase(std::remove(source_order.begin(),source_order.end(),index),source_order.end());
        source_order.insert(source_order.begin(),index);
    }else throw std::runtime_error("unknown archive action: "+action);
    rebuild_members();lua_pushinteger(state,0);return 1;
}
std::vector<size_t> checked_archive_order(const std::vector<std::pair<std::string,bool>>& rows){
    need(rows.size()<=sources.size(),"archive checkpoint exceeds current resource inventory");
    std::vector<size_t> order;std::set<size_t> seen;
    for(const auto& row:rows){
        auto found=std::find_if(sources.begin(),sources.end(),
            [&](const auto& source){return key(source.name)==key(row.first);});
        need(found!=sources.end(),"saved archive is unavailable: "+row.first);
        const auto index=size_t(found-sources.begin());
        need(seen.insert(index).second,"duplicate saved archive: "+row.first);
        order.push_back(index);
    }
    for(size_t index=0;index<sources.size();++index)if(!seen.count(index))order.push_back(index);
    return order;
}
int archive_state(lua_State* state){
    const auto action=argument(state,1);
    if(action=="restore"||action=="validate"){
        luaL_checktype(state,2,LUA_TTABLE);
        std::vector<std::pair<std::string,bool>> rows;
        for(size_t i=1;i<=lua_objlen(state,2);++i){
            lua_rawgeti(state,2,int(i));luaL_checktype(state,-1,LUA_TTABLE);
            const auto name=field(state,-1,"name");
            const auto identity=field(state,-1,"text_identity");
            const auto pinned=archive_text_identity.find(key(name));
            need(identity.empty()||(pinned!=archive_text_identity.end()&&pinned->second==identity),
                 "saved archive text content changed: "+name);
            lua_getfield(state,-1,"active");need(lua_isboolean(state,-1),"invalid saved archive activation");
            const bool active=lua_toboolean(state,-1);lua_pop(state,2);
            rows.emplace_back(name,active);
        }
        auto order=checked_archive_order(rows);
        if(action=="restore"){
            for(auto& source:sources)source.active=false;
            for(size_t i=0;i<rows.size();++i)sources[order[i]].active=rows[i].second;
            source_order=std::move(order);rebuild_members();
        }
        lua_pushinteger(state,0);return 1;
    }
    need(action=="snapshot","unknown archive checkpoint action");
    lua_newtable(state);
    for(size_t i=0;i<source_order.size();++i){
        const auto& source=sources[source_order[i]];
        lua_newtable(state);text_field(state,"name",source.name);
        text_field(state,"text_identity",archive_text_identity.at(key(source.name)));
        lua_pushboolean(state,source.active);lua_setfield(state,-2,"active");
        lua_rawseti(state,-2,int(i+1));
    }
    return 1;
}
int identity(lua_State* state) {
    auto source=static_cast<jstring>(env->CallStaticObjectMethod(
        bridge,method("sourceIdentity","()Ljava/lang/String;")));checked_java();
    need(source!=nullptr,"game source identity unavailable");
    std::string identity=native_string(source);env->DeleteLocalRef(source);
    need(text_snapshot_ready,"text identity requested before validation");
    identity+="\ntext-resources-v2\n"+std::string(translation_mode=="local"?"local":"original");
    auto snapshot=text_snapshot;
    for(const auto& row:archive_text_snapshot)snapshot.emplace(row);
    for(const auto& row:snapshot)identity+="\n"+row.first+"\n"+row.second;
    auto result = hash(identity);
    lua_pushstring(state, result.c_str()); return 1;
}
int engine_requirements(lua_State* state) {
    auto source=read_member("start.mjo");
    need(source.size()>=32,"Majiro start script is missing or truncated");
    const std::string signature(reinterpret_cast<const char*>(source.data()),15);
    need(signature=="MajiroObjX1.000"||signature=="MajiroObjV1.000"||
        signature=="MjPlainBytecode","unsupported Majiro start script format");
    unsigned version=0;
    for(const auto& row:sources)if(!row.image_only)version=std::max(version,row.archive.version);
    need(version>=1&&version<=3,"unsupported Majiro archive generation");
    lua_newtable(state);text_field(state,"family","Majiro");
    text_field(state,"script_signature",signature);
    number_field(state,"archive_version",version);
    auto rows = static_cast<jobjectArray>(env->CallStaticObjectMethod(
        bridge, method("engineFeatures", "()[Ljava/lang/String;")));
    required_java(rows,"engine features unavailable");
    lua_newtable(state);
    const auto count = env->GetArrayLength(rows);
    for (jsize index = 0; index < count; ++index) {
        auto row = static_cast<jstring>(env->GetObjectArrayElement(rows, index));
        const auto text = native_string(row);
        lua_pushlstring(state, text.data(), text.size());
        lua_rawseti(state, -2, index + 1);
        env->DeleteLocalRef(row);
    }
    env->DeleteLocalRef(rows);
    lua_setfield(state,-2,"features");
    return 1;
}
int image_metadata(lua_State* state) {
    const auto resource=image_resource(argument(state,1));
    auto name=resource.derived_mask()?resource.alpha_source:resource.name;
    std::vector<uint8_t> bytes;
    if(resource.missing_page){
        bytes={};
    }else if(loose_names.count(key(name))){
        bytes=java_read(name);if(bytes.size()>32)bytes.resize(32);
    }else{
        const auto& entry=members.at(key(name));
        bytes=read_at(sources[entry.archive].descriptor,sources[entry.archive].base_offset+entry.member.offset,std::min<size_t>(entry.member.size,32));
    }
    uint32_t w = resource.missing_page?1:0, h = resource.missing_page?1:0;
    auto little = [&](size_t i) { return uint32_t(bytes[i]) | uint32_t(bytes[i + 1]) << 8
        | uint32_t(bytes[i + 2]) << 16 | uint32_t(bytes[i + 3]) << 24; };
    if (bytes.size() >= 20 && bytes[0] == 0x98) { w = little(8); h = little(12); }
    else if (bytes.size() >= 24 && bytes[0] == 0x89) {
        w = __builtin_bswap32(little(16)); h = __builtin_bswap32(little(20));
    }else if(bytes.size()>=26&&bytes[0]=='B'&&bytes[1]=='M'){
        const auto header=little(14);
        if(header>=40){
            w=little(18);const int64_t height=int32_t(little(22));
            h=uint32_t(height<0?-height:height);
        }else if(header==12){
            w=uint32_t(bytes[18])|uint32_t(bytes[19])<<8;
            h=uint32_t(bytes[20])|uint32_t(bytes[21])<<8;
        }
    }
    need(w && h && w <= 32768 && h <= 32768, "image metadata dimensions");
    lua_newtable(state); text_field(state, "name", resource.name);
    number_field(state, "width", w); number_field(state, "height", h);
    number_field(state, "depth", resource.derived_mask()||name.ends_with(".rc8") ? 8 : 32);
    number_field(state, "source_depth", resource.derived_mask()||name.ends_with(".rc8") ? 8 : 32);
    return 1;
}
int image_asset(lua_State* state) {
    auto name=image_resource(argument(state,1)).name;
    lua_pushlstring(state,name.data(),name.size());
    lua_replace(state, 1); image_metadata(state);
    lua_pushstring(state,name.c_str()); lua_setfield(state, -2, "file"); return 1;
}
int script(lua_State* state) {
    std::string name = argument(state, 1);
    majiro::TextSource source;auto data=read_member(name,&source);
    push_source_script(state,name,data,source);
    return 1;
}
int graphics(lua_State* state) {
    auto request=argument(state,1);
    const bool saved_pages_only=request.rfind("checkpoint_export_saved ",0)==0||
        request=="checkpoint_drop_saved";
    if(movie_texture_mode&&!saved_pages_only){
        if(logic_executor)logic_executor->call([]{refresh_movie_frame();});else refresh_movie_frame();
    }
    const bool presenting=request.rfind("present",0)==0;
    // Lua only opts ordinary updates into reuse. Bootstrap, explicit waits
    // and owner-side presentations must keep their display boundary.
    PresentationCollection collection{presenting&&lua_toboolean(state,2),{}};
    auto& present_draws=collection.draws;
    if(present_receipt_batched&&presenting&&logic_executor&&!logic_executor->is_owner())
        presentation_collection=&collection;
    std::string result;
    try{result=majiro::pixels::command(request);}
    catch(...){
        presentation_collection=nullptr;
        for(auto& draw:present_draws)dispatch_presentation(std::move(draw));
        throw;
    }
    presentation_collection=nullptr;
    if(presenting&&result.rfind("OK",0)==0){
        const auto sequence=++submitted_sequence;
        const bool overlap=async_presenter&&collection.ordinary&&
            !movie_surface_active&&!movie_texture_mode;
        auto complete=[sequence]{completed_sequence=sequence;};
        if(!present_draws.empty()){
            ++present_receipt_batches;
            for(size_t i=0;i<present_draws.size();++i){
                if(i+1==present_draws.size())
                    schedule_presentation_with_receipt(std::move(present_draws[i]),complete,overlap);
                else dispatch_presentation(std::move(present_draws[i]));
            }
        }else{
            // An unchanged request can still be an explicit source boundary
            // for the previous staged frame. Preserve its pending receipts.
            schedule_presentation_with_receipt({},complete,overlap);
        }
    }else for(auto& draw:present_draws)dispatch_presentation(std::move(draw));
    if(result.rfind("ERR",0)==0){
        auto operation=request.substr(0,request.find('\n'));
        if(operation.size()>180)operation.resize(180);
        debug("pixel_error="+result+" operation="+operation);
    }
    lua_pushlstring(state, result.data(), result.size()); return 1;
}
int graphics_typed(lua_State* state) {
    if(movie_texture_mode){
        if(logic_executor)logic_executor->call([]{refresh_movie_frame();});else refresh_movie_frame();
    }
    const auto operation=argument(state,1);
    const auto count=lua_gettop(state)-1;
    need(count>0&&count<=11,"structured graphics operand count");
    std::array<int64_t,11> values;
    for(int n=0;n<count;++n) {
        const auto value=double(luaL_checknumber(state,n+2));
        need(std::isfinite(value)&&std::trunc(value)==value&&std::abs(value)<=9007199254740991.0,
            "structured graphics operand must be an exact integer");
        values[size_t(n)]=int64_t(value);
    }
    const auto result=majiro::pixels::command_typed(operation,values.data(),size_t(count));
    if(result.rfind("ERR",0)==0)debug("pixel_error="+result+" structured_operation="+operation);
    lua_pushlstring(state,result.data(),result.size());return 1;
}
int present_receipt(lua_State* state){lua_pushnumber(state,double(completed_sequence.load()));return 1;}
int native_vm_run(lua_State* state){return majiro::native_vm_run(state);}
int render_backend(lua_State* state){
    const auto selected=argument(state,1);
    need(selected=="cpu"||selected=="gpu"||selected=="auto","render backend must be cpu, gpu or auto");
    std::string reason;
    backend_restore.reset();
    gles3_available=presentation.resident.initialize(renderer,reason);
    if(gles3_available)majiro::android_host::video_shared::set_share(
        presentation.resident.shared_display(),presentation.resident.shared_context());
    gpu_backend=selected!="cpu"&&gles3_available;
    majiro::pixels::display_lists(gpu_backend);
    if(selected!="cpu"&&!gles3_available)debug("GLES3 unavailable; CPU renderer: "+reason);
    lua_pushstring(state,gpu_backend?"gpu":"cpu");return 1;
}
int external_save(lua_State* state){
    auto action=java_string(argument(state,1)),data=java_string(argument(state,2));
    auto result=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("externalSave","(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),action,data));
    env->DeleteLocalRef(action);env->DeleteLocalRef(data);checked_java();
    auto text=native_string(result);env->DeleteLocalRef(result);
    lua_pushlstring(state,text.data(),text.size());return 1;
}
int storage(lua_State* state) {
    size_t length=0;
    const auto* bytes=luaL_checklstring(state,1,&length);
    const std::string_view request(bytes,length);
    // Hash requests carry raw bytes, including NUL and invalid UTF-8. Converting
    // them to a Java String would replace bytes before SHA-256 sees them.
    if(request.starts_with("sha256\n")){
        const auto result="OK "+hash(request.substr(7));
        lua_pushlstring(state,result.data(),result.size());return 1;
    }
    const bool writing=request.starts_with("save_write ");
    if(writing||request.starts_with("save_read ")){
        const auto newline=request.find('\n');
        const auto name=request.substr(0,newline).substr(writing?11:10);
        if(name.ends_with(".mjb")){
            need(name.size()<=120,"invalid save chunk name");
            if(writing){
                const auto data=newline==std::string_view::npos?std::string_view{}:request.substr(newline+1);
                need(data.size()<=60000,"save chunk exceeds logical limit");
                auto write=method("writeSaveChunk","(Ljava/lang/String;[B)V");
                auto payload=byte_array(data);
                auto file=java_string(std::string(name));
                env->CallStaticVoidMethod(bridge,write,file,payload);
                env->DeleteLocalRef(file);env->DeleteLocalRef(payload);checked_java();
                lua_pushliteral(state,"OK");return 1;
            }
            auto read=method("readSaveChunk","(Ljava/lang/String;)[B");
            auto file=java_string(std::string(name));
            auto data=static_cast<jbyteArray>(env->CallStaticObjectMethod(bridge,read,file));
            env->DeleteLocalRef(file);checked_java();
            if(!data){lua_pushliteral(state,"OK absent");return 1;}
            const auto size=env->GetArrayLength(data);
            if(size<1||size>60001){
                env->DeleteLocalRef(data);
                throw std::runtime_error("invalid save chunk transport size");
            }
            // Copy once from Java into the framed reply, excluding the
            // decoder's final flag from the Lua string and its SHA-256.
            std::string reply(8+size,'\0');
            std::memcpy(reply.data(),"OK data\n",8);
            env->GetByteArrayRegion(data,0,size,reinterpret_cast<jbyte*>(reply.data()+8));
            env->DeleteLocalRef(data);checked_java();
            const char packed=reply.back();
            need(packed==0||packed==1,"invalid save chunk transport flag");
            lua_pushlstring(state,reply.data(),reply.size()-1);
            lua_pushboolean(state,packed==1);return 2;
        }
    }
    auto input = java_string(std::string(request));
    auto result = static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("storage", "(Ljava/lang/String;)Ljava/lang/String;"), input));
    env->DeleteLocalRef(input); checked_java(); auto text = native_string(result); env->DeleteLocalRef(result);
    lua_pushlstring(state, text.data(), text.size()); return 1;
}
int dialog(lua_State* state) {
    const auto action_name=argument(state,1);
    auto action=java_string(action_name),token=java_string(argument(state,2));
    jstring message=nullptr,caption=nullptr,empty=nullptr;
    if(!action_strings_optimized||action_name=="begin"){
        message=java_string(argument(state,4));caption=java_string(argument(state,5));
    }else{
        empty=env->NewStringUTF("");message=empty;caption=empty;
        host_action_strings_avoided+=2;
    }
    auto output=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("modalDialog","(Ljava/lang/String;Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
        action,token,int(luaL_checknumber(state,3)),message,caption));
    env->DeleteLocalRef(action);env->DeleteLocalRef(token);
    if(empty)env->DeleteLocalRef(empty);
    else{env->DeleteLocalRef(message);env->DeleteLocalRef(caption);}
    checked_java();
    auto result=native_string(output);env->DeleteLocalRef(output);
    lua_pushlstring(state,result.data(),result.size());return 1;
}
int debug_output(lua_State* state) {
    auto text=java_string(argument(state,1)),script=java_string(argument(state,2));
    env->CallStaticVoidMethod(bridge,
        method("diagnosticOutput","(Ljava/lang/String;Ljava/lang/String;I)V"),
        text,script,int(luaL_checknumber(state,3)));
    env->DeleteLocalRef(text);env->DeleteLocalRef(script);checked_java();return 0;
}
int startup_phase(lua_State* state) {
    debug("startup phase="+argument(state,1)+" elapsed_ms="+
          std::to_string(SDL_GetTicks()-startup_started)+
          " lua_kib="+std::to_string(lua_gc(state,LUA_GCCOUNT,0)));
    return 0;
}
int load_font(lua_State* state) {
    auto name=java_string(argument(state,1));
    bool result=env->CallStaticBooleanMethod(bridge,method("loadFont","(Ljava/lang/String;)Z"),name);
    env->DeleteLocalRef(name);checked_java();lua_pushboolean(state,result);return 1;
}
int resize_window(lua_State* state) {
    int width=int(luaL_checknumber(state,1)),height=int(luaL_checknumber(state,2));
    need(width>0&&height>0&&width<=32768&&height<=32768,"invalid virtual client dimensions");
    auto window=SDL_GetRenderWindow(renderer);
    if(!(SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN))
        need(SDL_SetWindowSize(window,width,height),SDL_GetError());
    need(SDL_SetRenderLogicalPresentation(renderer,width,height,SDL_LOGICAL_PRESENTATION_LETTERBOX),SDL_GetError());
    presentation.redraw();++shared_scene_epoch;
    lua_pushboolean(state,true);return 1;
}
int wallpaper(lua_State* state) {
    auto image=load_image(argument(state,1));
    std::vector<jint> values(size_t(image.width)*image.height);
    for(size_t i=0;i<values.size();++i)
        values[i]=jint(uint32_t(image.rgba[i*4+3])<<24|uint32_t(image.rgba[i*4])<<16|
            uint32_t(image.rgba[i*4+1])<<8|image.rgba[i*4+2]);
    auto array=int_array(values);
    int result=env->CallStaticIntMethod(bridge,method("wallpaper","(II[II)I"),
        int(image.width),int(image.height),array,int(luaL_checknumber(state,2)));
    env->DeleteLocalRef(array);checked_java();lua_pushinteger(state,result);return 1;
}
int change_cursor(lua_State* state) {
    auto bytes=java_read("movie/"+argument(state,1));
    need(bytes.size()>=22,"cursor resource missing or truncated");
    auto u16=[&](size_t at){need(at+2<=bytes.size(),"cursor header truncated");
        return unsigned(bytes[at])|(unsigned(bytes[at+1])<<8);};
    auto u32=[&](size_t at){need(at+4<=bytes.size(),"cursor field truncated");
        return uint32_t(bytes[at])|uint32_t(bytes[at+1])<<8|uint32_t(bytes[at+2])<<16|uint32_t(bytes[at+3])<<24;};
    need(u16(0)==0&&u16(2)==2&&u16(4)>0,"invalid Windows cursor directory");
    size_t offset=u32(18),length=u32(14);need(offset<=bytes.size()&&length<=bytes.size()-offset,"cursor data range");
    need(length>=40&&u32(offset)>=40,"unsupported cursor DIB");
    unsigned width=u32(offset+4),height=u32(offset+8)/2,depth=u16(offset+14);
    need(width>0&&height>0&&width<=256&&height<=256&&depth==32&&u32(offset+16)==0,
        "only uncompressed 32-bit cursor DIB is supported");
    size_t begin=offset+u32(offset),size=size_t(width)*height*4;
    need(begin<=bytes.size()&&size<=bytes.size()-begin,"cursor pixels truncated");
    std::vector<uint8_t> rgba(size);
    for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x){
        size_t from=begin+(size_t(height-y-1)*width+x)*4,to=(size_t(y)*width+x)*4;
        rgba[to]=bytes[from+2];rgba[to+1]=bytes[from+1];rgba[to+2]=bytes[from];rgba[to+3]=bytes[from+3];
    }
    auto surface=SDL_CreateSurfaceFrom(int(width),int(height),SDL_PIXELFORMAT_RGBA32,rgba.data(),int(width*4));
    need(surface!=nullptr,SDL_GetError());
    auto cursor=SDL_CreateColorCursor(surface,int(u16(10)),int(u16(12)));SDL_DestroySurface(surface);
    need(cursor!=nullptr,SDL_GetError());need(SDL_SetCursor(cursor),SDL_GetError());
    if(script_cursor)SDL_DestroyCursor(script_cursor);script_cursor=cursor;
    lua_pushboolean(state,true);return 1;
}
int set_clock(lua_State* state) {
    clock_adjust = uint64_t(luaL_checknumber(state, 1)) - (SDL_GetTicks() - began); return 0;
}
int monotonic_seconds(lua_State* state) {
    lua_pushnumber(state,double(SDL_GetTicksNS())*1e-9);return 1;
}
int platform(lua_State* state) {
    auto action=argument(state,1);
    if(action=="caps_get"){
        lua_pushinteger(state,(SDL_GetModState()&SDL_KMOD_CAPS)?1:0);return 1;
    }
    if(action=="service_events"){
        SDL_PumpEvents();
        auto window=SDL_GetRenderWindow(renderer);
        if(window)SDL_RaiseWindow(window);
        lua_pushinteger(state,0);return 1;
    }
    luaL_checktype(state,2,LUA_TTABLE);
    auto parameter=[&](int at){
        lua_rawgeti(state,2,at);double result=luaL_checknumber(state,-1);lua_pop(state,1);return result;
    };
    if(action=="caps_set"){
        auto mods=SDL_GetModState();
        SDL_SetModState(static_cast<SDL_Keymod>(parameter(1)!=0
            ?mods|SDL_KMOD_CAPS:mods&~SDL_KMOD_CAPS));
    }else if(action=="cursor_visible"){
        need(parameter(1)!=0?SDL_ShowCursor():SDL_HideCursor(),SDL_GetError());
    }else if(action=="display_scale"){
        auto value=parameter(1);
        auto window=SDL_GetRenderWindow(renderer);
        if(!(SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN))
            need(SDL_SetWindowSize(window,value==2?800:1024,value==2?450:576),SDL_GetError());
    }else if(action=="fullscreen_mode"){
        int minimum_w=int(parameter(1)),minimum_h=int(parameter(2));
        auto display=SDL_GetDisplayForWindow(SDL_GetRenderWindow(renderer));
        int count=0;auto modes=SDL_GetFullscreenDisplayModes(display,&count);
        int best_w=0,best_h=0;
        for(int at=0;at<count;++at){
            auto mode=modes[at];
            if(mode->w>=minimum_w&&mode->h>=minimum_h&&
                (best_w==0||int64_t(mode->w)*mode->h<int64_t(best_w)*best_h)){
                best_w=mode->w;best_h=mode->h;
            }
        }
        SDL_free(modes);
        if(best_w==0){
            auto mode=SDL_GetDesktopDisplayMode(display);need(mode!=nullptr,SDL_GetError());
            best_w=mode->w;best_h=mode->h;
        }
        lua_newtable(state);lua_pushinteger(state,best_w);lua_rawseti(state,-2,1);
        lua_pushinteger(state,best_h);lua_rawseti(state,-2,2);return 1;
    }else if(action=="cursor_move"){
        cursor_warp_x=float(parameter(1));cursor_warp_y=float(parameter(2));cursor_warp_pending=true;
        float wx=0,wy=0;
        need(SDL_RenderCoordinatesToWindow(renderer,cursor_warp_x,cursor_warp_y,&wx,&wy),SDL_GetError());
        SDL_WarpMouseInWindow(SDL_GetRenderWindow(renderer),wx,wy);
    }else throw std::runtime_error("unsupported platform action: "+action);
    lua_pushinteger(state,0);return 1;
}
int screen_mode(lua_State* state) {
    bool desired = lua_toboolean(state, 1);
    auto window = SDL_GetRenderWindow(renderer);
    need(window != nullptr && SDL_SetWindowFullscreen(window, desired), SDL_GetError());
    lua_pushboolean(state, (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0);
    return 1;
}
int screen_fit(lua_State* state) {
    auto value=argument(state,1);
    char* end=nullptr;auto fit=std::strtol(value.c_str(),&end,10)!=0;
    int width=0,height=0;
    SDL_RendererLogicalPresentation mode;
    need(SDL_GetRenderLogicalPresentation(renderer,&width,&height,&mode),SDL_GetError());
    if(width<=0||height<=0){
        width=screen_width;height=screen_height;
    }
    need(width>0&&height>0,"screen fit requires initialized game dimensions");
    need(SDL_SetRenderLogicalPresentation(renderer,width,height,
        fit?SDL_LOGICAL_PRESENTATION_LETTERBOX:SDL_LOGICAL_PRESENTATION_STRETCH),SDL_GetError());
    presentation.redraw();++shared_scene_epoch;
    lua_pushinteger(state,0);return 1;
}
int font_dialog(lua_State* state) {
    auto current = java_string(argument(state, 1));
    auto selected = static_cast<jstring>(env->CallStaticObjectMethod(
        bridge, method("fontDialog", "(Ljava/lang/String;I)Ljava/lang/String;"), current,
        int(luaL_optnumber(state,2,0))));
    env->DeleteLocalRef(current); checked_java();
    auto result = native_string(selected); env->DeleteLocalRef(selected);
    lua_pushlstring(state, result.data(), result.size()); return 1;
}
int font_filter(lua_State* state) {
    auto filter=java_string(argument(state,1));
    env->CallStaticVoidMethod(bridge,method("fontFilter","(Ljava/lang/String;)V"),filter);
    env->DeleteLocalRef(filter);checked_java();return 0;
}
int media_asset(lua_State* state) {
    auto name=argument(state,1);
    const auto normalized=key(name);
    auto found=audio_cache.find(normalized);
    auto verify_content = [](const std::string& filename, uint64_t bytes) {
        auto path = java_string(filename);
        auto valid = env->CallStaticBooleanMethod(bridge,
            method("isMediaCacheValid", "(Ljava/lang/String;J)Z"), path, jlong(bytes));
        env->DeleteLocalRef(path); checked_java();
        return valid == JNI_TRUE;
    };
    if (found == audio_cache.end() ||
        !majiro::android_host::cached_media_file_valid(
            found->second.path, found->second.bytes, verify_content)) {
        auto filename = java_string(name);
        auto path = static_cast<jstring>(env->CallStaticObjectMethod(
            bridge, method("cacheMediaFile", "(Ljava/lang/String;)Ljava/lang/String;"), filename));
        checked_java();
        std::optional<int64_t> duration;
        if (!path) {
            auto member = members.find(normalized);
            need(member != members.end(), "audio resource not found: " + name);
            const auto& entry = member->second;
            const auto& source = sources[entry.archive];
            path = static_cast<jstring>(env->CallStaticObjectMethod(bridge,
                method("cacheMediaRegion", "(Ljava/lang/String;IJJ)Ljava/lang/String;"),
                filename, jint(source.descriptor), jlong(source.base_offset+entry.member.offset), jlong(entry.member.size)));
            checked_java();
            if (normalized.ends_with(".ogg") || normalized.ends_with(".wav")) {
                try {
                    duration=majiro::android_host::archive_duration_ms(entry.member.size,
                        [&](uint32_t offset,uint32_t count) {
                            return read_at(source.descriptor,source.base_offset+entry.member.offset+offset,count);
                        });
                } catch (const std::runtime_error&) {
                    // Some providers only support the descriptor opened by Java.
                }
            }
        }
        env->DeleteLocalRef(filename);
        if (!duration)
            duration=env->CallStaticLongMethod(bridge, method("duration", "(Ljava/lang/String;)J"), path);
        checked_java(); auto cached_path = native_string(path); env->DeleteLocalRef(path);
        auto size = std::filesystem::file_size(cached_path);
        audio_cache[normalized]={cached_path,double(*duration),uint64_t(size)};
        found=audio_cache.find(normalized);
    }
    lua_newtable(state); text_field(state, "file", found->second.path);
    number_field(state, "duration_ms", found->second.duration); return 1;
}
int audio(lua_State* state) {
    if(argument(state,1)=="frequency"){
        auto id=java_string(field(state,2,"id"));
        bool result=env->CallStaticBooleanMethod(bridge,method("audioFrequency","(Ljava/lang/String;I)Z"),
            id,int(numeric(state,2,"frequency")));
        env->DeleteLocalRef(id);checked_java();lua_pushboolean(state,result);return 1;
    }
    const auto action_name=argument(state,1);
    auto action=java_string(action_name),id=java_string(field(state,2,"id"));
    jstring file=nullptr,loop_file=nullptr,empty=nullptr;
    if(!action_strings_optimized||action_name=="play"||action_name=="replace"){
        file=java_string(field(state,2,"file"));loop_file=java_string(field(state,2,"loop_file"));
    }else{
        empty=env->NewStringUTF("");file=empty;loop_file=empty;
        host_action_strings_avoided+=2;
    }
    bool result=env->CallStaticBooleanMethod(bridge,
        method("audio","(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZIIIIZ)Z"),
        action,id,file,loop_file,boolean(state,2,"loop"),
        int(numeric(state,2,"volume",1000)),int(numeric(state,2,"pan")),int(numeric(state,2,"fade_ms")),
        int(numeric(state,2,"offset_ms")),boolean(state,2,"paused_at"));
    env->DeleteLocalRef(action);env->DeleteLocalRef(id);
    if(empty)env->DeleteLocalRef(empty);
    else{env->DeleteLocalRef(file);env->DeleteLocalRef(loop_file);}
    checked_java();lua_pushboolean(state,result);return 1;
}
int movie_command(const std::string& operation,const std::string& path,int volume,bool loop,jlong from,jlong to){
    auto action=java_string(operation),file=java_string(path);
    int result = env->CallStaticIntMethod(bridge,
        method("movie", "(Ljava/lang/String;Ljava/lang/String;IZJJ)I"),action,file,volume,
        jboolean(loop),from,to);
    env->DeleteLocalRef(action); env->DeleteLocalRef(file); checked_java();
    return result;
}
int movie_restore_command(const std::string& operation,const std::string& path,int volume,bool loop,
                          jlong from,jlong to,jlong position){
    auto action=java_string(operation),file=java_string(path);
    int result=env->CallStaticIntMethod(bridge,
        method("restoreMovie","(Ljava/lang/String;Ljava/lang/String;IZJJJ)I"),
        action,file,volume,jboolean(loop),from,to,position);
    env->DeleteLocalRef(action);env->DeleteLocalRef(file);checked_java();return result;
}
int movie_position(lua_State* state){
    auto position=env->CallStaticLongMethod(bridge,method("moviePosition","()J"));
    checked_java();lua_pushnumber(state,double(position));return 1;
}
void refresh_movie_frame(bool force_cpu){
    if(psp_display_owned())return;
    if(!movie_texture_mode&&!movie_surface_active)return;
    movie_shared_surface=false;
    if(!force_cpu&&gles3_available&&movie_surface_active){
        auto shared=static_cast<jintArray>(env->CallStaticObjectMethod(bridge,method("movieSharedFrame","()[I")));
        checked_java();
        if(shared){
            if(env->GetArrayLength(shared)>=5){
                jint metadata[5];env->GetIntArrayRegion(shared,0,5,metadata);checked_java();
                movie_shared_generation=metadata[0];
                movie_shared_surface=metadata[4]!=0&&metadata[0]!=movie_shared_disabled_generation;
                force_cpu=metadata[4]!=0&&metadata[0]==movie_shared_disabled_generation;
            }
            env->DeleteLocalRef(shared);
        }
        // Surface playback samples a shared GPU texture. CPU pages and
        // checkpoint queries continue through movieFrame on demand.
        if(movie_shared_surface)return;
    }
    auto array=static_cast<jintArray>(env->CallStaticObjectMethod(bridge,method(force_cpu?"movieCpuFrame":"movieFrame","()[I")));
    checked_java();
    if(!array){
        if(force_cpu){movie_rgba={};movie_sequence=-1;presentation.movie.changed();}
        return;
    }
    jsize count=env->GetArrayLength(array);
    need(count>=3,"movie RGBA frame missing dimensions");
    jint head[3];env->GetIntArrayRegion(array,0,3,head);checked_java();
    if(head[2]==movie_sequence){env->DeleteLocalRef(array);return;}
    need(head[0]>0&&head[1]>0&&uint64_t(head[0])*head[1]<=16u*1024*1024
         &&uint64_t(head[0])*head[1]+3==uint64_t(count),"movie RGBA frame bounds");
    movie_rgba.width=unsigned(head[0]);movie_rgba.height=unsigned(head[1]);
    movie_rgba.rgba.resize(size_t(count-3)*4);
    // The ARM64 Java producer publishes little-endian words containing RGBA
    // bytes. Preserve the payload, including alpha, with one JNI bulk copy.
    static_assert(sizeof(jint)==4);
    env->GetIntArrayRegion(array,3,count-3,reinterpret_cast<jint*>(movie_rgba.rgba.data()));
    env->DeleteLocalRef(array);checked_java();
    movie_sequence=head[2];
    if(movie_texture_mode&&movie_page>0){
        auto response=majiro::pixels::command("frame "+std::to_string(movie_page)+" movie://texture");
        need(response.rfind("OK",0)==0,response);
    }else if(movie_surface_active){
        presentation.movie.changed();
    }
}
void fallback_shared_movie(const std::string& reason){
    debug(reason);
    movie_shared_disabled_generation=movie_shared_generation;movie_shared_surface=false;
    refresh_movie_frame(true);
}
void publish_scene_revision(bool cpu,bool ordinary){
    shared_scene_is_cpu=cpu;
    // Clocks for movie start, surface changes and explicit redraws advance
    // separately. A hidden ordinary scene alone cannot change the output.
    if(ordinary&&movie_surface_active&&movie_shared_surface&&movie_clear_background&&
       !movie_texture_mode&&!psp_display_owned())return;
    ++shared_scene_epoch;
}
bool draw_shared_movie(){
    if(!movie_shared_surface||!movie_surface_active||psp_display_owned())return false;
    if(!presentation.native_available()){
        fallback_shared_movie("GLES presentation retired; using the SDL fallback");return false;
    }
    auto& resident=presentation.resident;
    std::string error;
    if(!movie_clear_background&&!shared_scene_is_cpu&&!presentation.prepare_shared_scene(renderer,error)){
        fallback_shared_movie("shared video scene rendering failed: "+error);return false;
    }
    if(!movie_clear_background&&shared_scene_is_cpu&&shared_scene_revision!=screen_cpu_updates){
        if(!resident.scene_frame(renderer,screen_width,screen_height,screen_pixels(),screen_cpu_updates,error)){
            fallback_shared_movie("shared video scene upload failed: "+error);return false;
        }
        shared_scene_revision=screen_cpu_updates;
    }
    // A forced presentation, a changed scene or a replacement surface must
    // sample even the last decoded frame. Generation zero never matches a session.
    const bool same_output=shared_drawn_scene_epoch==shared_scene_epoch;
    majiro::android_host::video_shared::Frame frame;
    // Acquire, draw and fence on the same retained presenter context. A
    // duplicate poll needs no round trip through SDL's EGL context either.
    if(!resident.with_context([&]{
        frame=majiro::android_host::video_shared::acquire_latest(movie_shared_generation,
            same_output?shared_drawn_movie_generation:0,shared_drawn_movie_sequence);
        return true;
    },error,true)){
        fallback_shared_movie("shared video context unavailable: "+error);return false;
    }
    // Before the first decoded frame, publish the requested scene/black
    // background once. A present receipt must still refer to an actual swap.
    if(!frame){
        if(same_output)return true;
        if(!resident.draw_shared(renderer,0,1,1,movie_rect,!movie_clear_background,error)){
            fallback_shared_movie("shared video background presentation failed: "+error);return false;
        }
        presentation.external_presented();
        shared_drawn_scene_epoch=shared_scene_epoch;return true;
    }
    const bool ok=resident.draw_shared(renderer,frame.texture,frame.width,frame.height,movie_rect,
        !movie_clear_background,error);
    std::string release_error;
    // On draw failure, return to SDL even if the consumer fence succeeds.
    const bool released=resident.with_context([&]{
        return majiro::android_host::video_shared::release(frame.token);
    },release_error,ok);
    if(!released)majiro::android_host::video_shared::retire(frame.token);
    if(!ok||!released){
        fallback_shared_movie("shared video presentation failed: "+error+release_error);return false;
    }
    presentation.external_presented();
    if(frame.generation!=shared_drawn_movie_generation||frame.sequence!=shared_drawn_movie_sequence){
        ++shared_movie_frames;shared_movie_cpu_bytes_avoided+=uint64_t(frame.width)*frame.height*4;
    }
    shared_drawn_movie_generation=frame.generation;shared_drawn_movie_sequence=frame.sequence;
    shared_drawn_scene_epoch=shared_scene_epoch;
    return true;
}
int movie(lua_State* state) {
    auto action=argument(state,1);
    if(action=="texture_width"){lua_pushnumber(state,movie_rgba.width);return 1;}
    if(action=="texture_height"){lua_pushnumber(state,movie_rgba.height);return 1;}
    if(action=="texture"){
        int active=movie_command("status","",1000,false,0,-1);
        if(active)refresh_movie_frame();
        lua_pushnumber(state,active&&movie_texture_mode?movie_page:0);return 1;
    }
    bool playing=action=="play"||action=="play_repeat"||action=="play_fromto"||action=="texture_play";
    if(playing){
        if(movie_page>0){
            majiro::pixels::command("release "+std::to_string(movie_page));
            movie_page=0;
        }
        movie_texture_mode=action=="texture_play";movie_surface_active=!movie_texture_mode;
        movie_clear_background=numeric(state,2,"clear",1)!=0;
        movie_sequence=-1;movie_rgba={};movie_shared_surface=false;movie_shared_generation=0;++shared_scene_epoch;
        presentation.movie.invalidate();presentation.redraw();
        movie_rect={float(numeric(state,2,"x")),float(numeric(state,2,"y")),
                    float(numeric(state,2,"width",screen_width>0?screen_width:1280)),
                    float(numeric(state,2,"height",screen_height>0?screen_height:720))};
        if(movie_texture_mode){
            movie_page=int(numeric(state,2,"page_hint"));
            need(movie_page>0,"movie texture requires reserved page identifier");
        }
    }
    const bool detach=action=="checkpoint_detach";
    const auto position=numeric(state,2,"resume_position_ms",-1);
    int result=playing&&position>=0
        ?movie_restore_command(action,field(state,2,"file"),int(numeric(state,2,"volume",1000)),
            boolean(state,2,"repeat_play"),jlong(numeric(state,2,"range_from")),
            jlong(numeric(state,2,"range_to",-1)),jlong(position))
        :movie_command(detach?"stop":action,field(state,2,"file"),int(numeric(state,2,"volume",1000)),
            boolean(state,2,"repeat_play"),jlong(numeric(state,2,"range_from")),
            jlong(numeric(state,2,"range_to",-1)));
    if(playing)refresh_movie_frame();
    if(action=="status"&&result==0&&movie_surface_active){movie_surface_active=false;presentation.redraw();}
    if(action=="stop"||action=="texture_stop"||detach){
        if(movie_page>0&&!detach)majiro::pixels::command("release "+std::to_string(movie_page));
        movie_page=0;movie_texture_mode=false;movie_surface_active=false;movie_rgba={};
        presentation.movie.invalidate();presentation.redraw();
    }
    lua_pushnumber(state, result); return 1;
}
int movies(lua_State* state) {
    auto list = static_cast<jobjectArray>(env->CallStaticObjectMethod(
        bridge, method("movies", "()[Ljava/lang/String;")));required_java(list,"movie list unavailable");
    lua_newtable(state);
    for (jsize i = 0; i < env->GetArrayLength(list); ++i) {
        auto text = static_cast<jstring>(env->GetObjectArrayElement(list, i));
        auto value = native_string(text); env->DeleteLocalRef(text);
        auto tab = value.find('\t'); need(tab != std::string::npos, "movie catalogue data");
        auto name = value.substr(0, tab);
        lua_newtable(state); text_field(state, "file", "movie/" + name);
        number_field(state, "duration_ms", std::stod(value.substr(tab + 1)));
        lua_setfield(state, -2, key(name).c_str());
    }
    env->DeleteLocalRef(list); return 1;
}
int movie_asset(lua_State* state) {
    const auto name=argument(state,1);
    auto filename=java_string(name);
    const auto duration=env->CallStaticLongMethod(bridge,
        method("movieDuration","(Ljava/lang/String;)J"),filename);
    env->DeleteLocalRef(filename);checked_java();
    if(duration<0){lua_pushnil(state);return 1;}
    lua_newtable(state);text_field(state,"file","movie/"+name);
    number_field(state,"duration_ms",double(duration));return 1;
}
#include "psp_movie.hpp"
#include "psp_display.hpp"
#include "psp_runtime_data.hpp"
#include "psp_raster.hpp"
#include "psp_vtimer.hpp"
#if __has_include("psp_math.generated.hpp")
int psp_trig(lua_State* state) {
    const auto input=static_cast<float>(lua_tonumber(state,1));
    const bool cosine=lua_tointeger(state,2)==1;
    const uint32_t bits=majiro::psp_math::word(input);
    // Nonfinite input stays on the MJO path, including its legacy NaN behavior.
    if ((bits&0x7fffffffu)>=0x7f800000u) lua_pushnumber(state,2.0);
    else lua_pushnumber(state,majiro::psp_math::real(majiro::psp_math::evaluate(bits,cosine)));
    return 1;
}
#endif
void host_functions() {
    lua_newtable(lua);
#define HOST(NAME) lua_pushcfunction(lua, guarded<NAME>); lua_setfield(lua, -2, #NAME)
#define PRODUCER(NAME) lua_pushcfunction(lua, (guarded<NAME,false>)); lua_setfield(lua, -2, #NAME)
    HOST(asset_text); HOST(game_text); HOST(resource_text); HOST(cp932);
    HOST(decode_bytes);HOST(service);HOST(translation);PRODUCER(text_mode);HOST(patch_configuration);
    HOST(patch_resource_names);HOST(text_resource_names);HOST(text_resource_pinned);HOST(seal_text_resources);
    HOST(pin_text_resource);
    HOST(encode_text);HOST(decode_text);HOST(set_text_identity);HOST(set_image_patches);
    HOST(archive_control);
    HOST(archive_state);
    HOST(script_file_read);HOST(script_file_write);
    HOST(member_names); HOST(identity); HOST(engine_requirements); HOST(image_metadata); HOST(script);
    if(image_asset_on_producer)lua_pushcfunction(lua,(guarded<image_asset,false>));
    else lua_pushcfunction(lua,(guarded<image_asset>));
    lua_setfield(lua,-2,"image_asset");
    PRODUCER(graphics);PRODUCER(graphics_typed); HOST(storage);HOST(external_save); HOST(dialog);HOST(platform); HOST(debug_output);HOST(startup_phase); HOST(load_font);
    lua_pushboolean(lua,1);lua_setfield(lua,-2,"deferred_save_pixels");
    lua_pushboolean(lua,1);lua_setfield(lua,-2,"event_driven_console");
    lua_pushboolean(lua,1);lua_setfield(lua,-2,"display_animation_clock");
    lua_pushboolean(lua,async_presenter&&present_receipt_batched);lua_setfield(lua,-2,"overlap_present");
    HOST(wallpaper); HOST(change_cursor);
    HOST(resize_window);
    HOST(font_filter);
    HOST(set_clock); PRODUCER(monotonic_seconds); HOST(screen_mode);HOST(screen_fit); HOST(font_dialog);
    HOST(media_asset); HOST(audio); HOST(movie); HOST(movie_position); HOST(movies); HOST(movie_asset);
    HOST(psp_movie);
    HOST(psp_display);
    PRODUCER(psp_data);
    PRODUCER(psp_raster);
#if __has_include("psp_math.generated.hpp")
    PRODUCER(psp_trig);
#endif
    HOST(psp_vtimer);
    HOST(picture_key);
    PRODUCER(present_receipt);HOST(render_backend);PRODUCER(native_vm_run);
#undef PRODUCER
#undef HOST
    lua_setglobal(lua, "HOST");
}
void initialize_sources() {
    env->CallStaticVoidMethod(bridge,method("requireReady","()V"));checked_java();
    auto mode=static_cast<jstring>(env->CallStaticObjectMethod(bridge,
        method("translationMode","()Ljava/lang/String;")));checked_java();
    translation_mode=native_string(mode);if(mode)env->DeleteLocalRef(mode);
    need(translation_mode=="original"||translation_mode=="local"||translation_mode=="online","invalid translation mode");
    patch_layers.clear();
    auto layers=static_cast<jobjectArray>(env->CallStaticObjectMethod(bridge,method("patchLayers","()[Ljava/lang/String;")));
    checked_java();need(layers!=nullptr,"patch layer declarations unavailable");
    for(jsize i=0;i<env->GetArrayLength(layers);++i){
        auto value=static_cast<jstring>(env->GetObjectArrayElement(layers,i));auto row=native_string(value);
        env->DeleteLocalRef(value);auto tab=row.find('\t'),last=row.find('\t',tab+1);
        need(tab!=std::string::npos&&last!=std::string::npos,"invalid patch layer declaration");
        patch_layers.push_back({row.substr(tab+1,last-tab-1),row.substr(0,tab),row.substr(last+1)});
    }
    env->DeleteLocalRef(layers);
    auto list = static_cast<jobjectArray>(env->CallStaticObjectMethod(bridge, method("archives", "()[Ljava/lang/String;")));
    required_java(list,"archive list unavailable");
    std::vector<std::string> rows;
    for (jsize i = 0; i < env->GetArrayLength(list); ++i) {
        auto text = static_cast<jstring>(env->GetObjectArrayElement(list, i));
        rows.push_back(native_string(text)); env->DeleteLocalRef(text);
    }
    env->DeleteLocalRef(list);
    // Java returns explicit highest-priority-first manifest layers, then
    // reverse-lexical base archives. Do not reorder declared patch precedence.
    for (const auto& row : rows) {
        auto first = row.find('\t'), second = row.find('\t', first + 1);
        need(first != std::string::npos && second != std::string::npos, "invalid archive descriptor");
        int fd = std::stoi(row.substr(first + 1, second - first - 1));
        const auto third=row.find('\t',second+1);
        uint64_t size = std::stoull(row.substr(second+1,third==std::string::npos?third:third-second-1));
        const auto fourth=third==std::string::npos?std::string::npos:row.find('\t',third+1);
        const auto scope=third==std::string::npos?std::string("original"):row.substr(third+1,fourth==std::string::npos?fourth:fourth-third-1);
        const uint64_t base_offset=fourth==std::string::npos?0:std::stoull(row.substr(fourth+1));
        const bool image_only=scope=="images";
        need(scope=="original"||image_only||scope=="cp932"||scope=="cp936"||scope=="utf-8"||
            scope=="untyped_local","unknown archive resource scope");
        need(size<=uint64_t(std::numeric_limits<off_t>::max()) &&
            base_offset<=uint64_t(std::numeric_limits<off_t>::max())-size, "archive offset overflow");
        majiro::ReadAt read = [fd,base_offset](uint64_t at, uint8_t* out, size_t count) {
            auto bytes = read_at(fd, base_offset+at, count); std::copy(bytes.begin(), bytes.end(), out);
        };
        auto archive = majiro::read_archive(read, size);
        size_t index = sources.size();
        for (const auto& member : archive.members) {
            auto name = archive_name(member.raw_name);
            if(image_only&&!majiro::image_archive_member(name))continue;
            members.emplace(key(name), Entry{index, member, name});
        }
        source_order.push_back(index);
        sources.push_back(Source{fd, size, std::move(archive),row.substr(0,first),true,image_only,scope,{},base_offset});
        pin_archive_text(sources.back());
        load_packaged_png_alpha(sources.back());
    }
    need(!sources.empty(), "no game archives found");
}

majiro::android_host::FrameView movie_frame() {
    return {int(movie_rgba.width),int(movie_rgba.height),&movie_rgba.rgba};
}
void reset_presentation(Uint32 type){
    auto& resident=presentation.resident;
    const auto old_display=resident.shared_display();
    const auto old_context=resident.shared_context();
    if(force_cpu_backend||!presentation.native_available())backend_restore.reset();
    else if(gles3_available&&old_context!=EGL_NO_CONTEXT&&old_display!=EGL_NO_DISPLAY)
        backend_restore=BackendRestore{resident.swaps,gpu_backend};
    else if(backend_restore)backend_restore->swaps_at_reset=resident.swaps;
    majiro::android_host::video_shared::reset_share();
    std::string ignored;
    resident.with_context([]{majiro::android_host::video_shared::collect_retired();return true;},ignored);
    gles3_available=false;movie_shared_surface=false;
    gpu_backend=false;majiro::pixels::display_lists(false);
    presentation.event(type);
    if(old_context!=EGL_NO_CONTEXT)
        majiro::android_host::video_shared::retire_destroyed_context(old_display,old_context);
    shared_scene_revision=0;++shared_scene_epoch;
}
// Between ticks only. Keep the existing CPU recovery frame and allow the
// detached decoder to finish in its own share group. No extra GL work here.
void restore_backend_after_swap(){
    if(!backend_restore)return;
    if(force_cpu_backend||!presentation.native_available()){
        backend_restore.reset();return;
    }
    const auto& resident=presentation.resident;
    if(render_paused||movie_surface_active||movie_texture_mode||psp_display_owned()||
       frame_presenter.pending()||presentation.needs_redraw()||
       resident.swaps==backend_restore->swaps_at_reset)return;
    const auto display=resident.shared_display();
    const auto context=resident.shared_context();
    if(display==EGL_NO_DISPLAY||context==EGL_NO_CONTEXT)return;
    majiro::android_host::video_shared::set_share(display,context);
    gles3_available=true;
    if(backend_restore->enable_lists){
        majiro::pixels::display_lists(true);
        gpu_backend=true;
    }
    backend_restore.reset();
}
std::string render_stats(bool detailed=true) {
    int output_width=0,output_height=0;
    bool output_ok=renderer&&SDL_GetRenderOutputSize(renderer,&output_width,&output_height);
    int logical_width=0,logical_height=0;
    SDL_RendererLogicalPresentation logical_mode=SDL_LOGICAL_PRESENTATION_DISABLED;
    const bool logical_ok=renderer&&SDL_GetRenderLogicalPresentation(renderer,&logical_width,&logical_height,&logical_mode);
    SDL_FRect logical_rect{};
    if(renderer)SDL_GetRenderLogicalPresentationRect(renderer,&logical_rect);
    auto name=renderer?SDL_GetRendererName(renderer):nullptr;
    auto window=renderer?SDL_GetRenderWindow(renderer):nullptr;
    const auto& gpu=presentation.resident;
    using UploadOrigin=majiro::render::Texture::UploadOrigin;
    std::ostringstream out;
    out<<"{\"schema\":1,\"application_id\":"<<json_string(application_id)
       <<",\"socket\":"<<json_string(majiro::android_host::socket_name(application_id))
       <<",\"renderer\":"<<json_string(name?name:"")
       <<",\"output_ok\":"<<(output_ok?"true":"false")
       <<",\"output_width\":"<<output_width<<",\"output_height\":"<<output_height
       <<",\"logical_ok\":"<<(logical_ok?"true":"false")
       <<",\"logical_width\":"<<logical_width<<",\"logical_height\":"<<logical_height
       <<",\"logical_mode\":"<<int(logical_mode)
       <<",\"logical_rect\":["<<logical_rect.x<<","<<logical_rect.y<<","<<logical_rect.w<<","<<logical_rect.h<<"]"
       <<",\"gpu_scene_width\":"<<gpu.pixels.width()<<",\"gpu_scene_height\":"<<gpu.pixels.height()
       <<",\"movie_rect\":["<<movie_rect.x<<","<<movie_rect.y<<","<<movie_rect.w<<","<<movie_rect.h<<"]"
       <<",\"window_flags\":"<<(window?uint64_t(SDL_GetWindowFlags(window)):0)
       <<",\"paused\":"<<(render_paused?"true":"false")
       <<",\"lua_kib\":"<<(lua?lua_gc(lua,LUA_GCCOUNT,0):0)
       <<",\"lua_collections\":"<<lua_memory.collections
       <<",\"lua_stack\":"<<(lua?lua_gettop(lua):0)
       <<",\"cpu_updates\":"<<screen_cpu_updates
       <<",\"vm_us\":"<<vm_time_us
       <<",\"tick_wall_us\":"<<tick_wall_us<<",\"logic_us\":"<<logic_time_us<<",\"owner_wait_us\":"<<owner_wait_us
       <<",\"host_ticks\":"<<host_ticks<<",\"event_wait_us\":"<<event_wait_us<<",\"event_wait_calls\":"<<event_wait_calls
       <<",\"display_frame_callbacks\":"<<display_frame_callbacks
       <<",\"display_frame_timeouts\":"<<display_frame_timeouts
       <<",\"wake_zero\":"<<wake_zero
       <<",\"wake_1\":"<<wake_1<<",\"wake_2_4\":"<<wake_2_4<<",\"wake_5_16\":"<<wake_5_16<<",\"wake_over_16\":"<<wake_over_16
       <<",\"present_us\":"<<present_time_us
       <<",\"compose_us\":"<<majiro::pixels::compose_us()
       <<",\"render_backend\":"<<json_string(gpu_backend?"gpu":"cpu")
       <<",\"gpu_uploads\":"<<presentation.resident.uploads
       <<",\"gpu_upload_bytes\":"<<presentation.resident.uploaded_bytes
       <<",\"gpu_full_texture_uploads\":"<<gpu.pixels.full_texture_uploads
       <<",\"gpu_partial_texture_uploads\":"<<gpu.pixels.partial_texture_uploads
       <<",\"gpu_unchanged_texture_versions\":"<<gpu.pixels.unchanged_texture_versions
       <<",\"gpu_partial_upload_regions\":"<<gpu.pixels.partial_upload_regions
       <<",\"gpu_partial_upload_bytes\":"<<gpu.pixels.partial_upload_bytes
       <<",\"gpu_asset_uploads\":"<<gpu.pixels.uploads_by_origin[size_t(UploadOrigin::asset)]
       <<",\"gpu_asset_upload_bytes\":"<<gpu.pixels.bytes_by_origin[size_t(UploadOrigin::asset)]
       <<",\"gpu_dynamic_uploads\":"<<gpu.pixels.uploads_by_origin[size_t(UploadOrigin::dynamic)]
       <<",\"gpu_dynamic_upload_bytes\":"<<gpu.pixels.bytes_by_origin[size_t(UploadOrigin::dynamic)]
       <<",\"gpu_barrier_uploads\":"<<gpu.pixels.uploads_by_origin[size_t(UploadOrigin::cpu_barrier)]
       <<",\"gpu_barrier_upload_bytes\":"<<gpu.pixels.bytes_by_origin[size_t(UploadOrigin::cpu_barrier)]
       <<",\"gpu_sample_upload_bytes\":"<<gpu.pixels.sample_uploaded_bytes
       <<",\"gpu_upload_us\":"<<gpu.pixels.upload_ns/1000
       <<",\"gpu_offscreen_us\":"<<gpu.pixels.offscreen_ns/1000
       <<",\"gpu_resident_bytes\":"<<presentation.resident.bytes()
       <<",\"gpu_frames\":"<<presentation.resident.frames
       <<",\"gpu_draws\":"<<presentation.resident.draws
       <<",\"gpu_evictions\":"<<presentation.resident.evictions
       <<",\"gpu_framebuffer_blits\":"<<presentation.resident.pixels.blits
       <<",\"gles_swaps\":"<<presentation.resident.swaps
       <<",\"egl_swap_us\":"<<gpu.swap_ns/1000
       <<",\"egl_context_switch_calls\":"<<gpu.context_switch_calls
       <<",\"egl_context_switch_us\":"<<gpu.context_switch_ns/1000
       <<",\"egl_renderer_flush_us\":"<<gpu.renderer_flush_ns/1000
       <<",\"submit_sequence\":"<<submitted_sequence<<",\"complete_sequence\":"<<completed_sequence
       <<",\"logic_worker\":"<<(logic_executor?"true":"false")
       <<",\"upload_bytes\":"<<(presentation.screen.uploaded_bytes+presentation.movie.uploaded_bytes)
       <<",\"jni_us\":"<<jni_time_us
       <<",\"diagnostics_optimized\":"<<(diagnostics_optimized?"true":"false")
       <<",\"diagnostic_queue_pending\":"<<(diagnostic_queue?diagnostic_queue->pending():0)
       <<",\"diagnostic_queue_written\":"<<(diagnostic_queue?diagnostic_queue->written.load():0)
       <<",\"diagnostic_queue_dropped\":"<<(diagnostic_queue?diagnostic_queue->dropped.load():0)
       <<",\"diagnostic_queue_failures\":"<<(diagnostic_queue?diagnostic_queue->failures.load():0)
       <<",\"image_cache_entries\":"<<image_cache.size()
       <<",\"image_cache_bytes\":"<<image_cache.bytes()
       <<",\"image_cache_hits\":"<<image_cache_hits
       <<",\"image_cache_misses\":"<<image_cache_misses
       <<",\"image_cache_evictions\":"<<image_cache_evictions
       <<",\"image_cache_budget\":"<<image_cache_budget
       <<",\"image_cache_lru\":"<<(image_cache.lru()?"true":"false")
       <<",\"image_cache_shared\":"<<(image_cache_shared?"true":"false")
       <<",\"image_cache_moved_insertions\":"<<image_cache.moved_insertions()
       <<",\"image_cache_moved_insertion_bytes\":"<<image_cache.moved_insertion_bytes()
       <<",\"image_cache_eviction_scan_entries\":"<<image_cache.eviction_scan_entries()
       <<",\"image_dependency_shared_loads\":"<<image_dependency_shared_loads
       <<",\"image_dependency_shared_bytes\":"<<image_dependency_shared_bytes
       <<",\"image_cache_output_copies\":"<<image_cache_output_copies
       <<",\"image_cache_output_copy_bytes\":"<<image_cache_output_copy_bytes
       <<",\"image_unique_move_returns\":"<<image_unique_move_returns
       <<",\"jni_method_hits\":"<<jni_method_hits
       <<",\"jni_method_lookups\":"<<jni_method_lookups
       <<",\"jni_class_hits\":"<<jni_class_hits
       <<",\"host_action_strings_avoided\":"<<host_action_strings_avoided
       <<",\"present_receipt_batches\":"<<present_receipt_batches
       <<",\"frame_copied_publications\":"<<frame_publication.copied_frames
       <<",\"frame_owned_publications\":"<<frame_publication.owned_frames
       <<",\"frame_publication_copy_bytes\":"<<frame_publication.copied_bytes
       <<",\"async_presenter\":"<<(async_presenter?"true":"false")
       <<",\"presenter_staged\":"<<frame_presenter.staged
       <<",\"presenter_drawn\":"<<frame_presenter.drawn
       <<",\"presenter_backpressure\":"<<frame_presenter.backpressure
       <<",\"presenter_coalesced\":"<<frame_presenter.coalesced
       <<",\"gles3_available\":"<<(gles3_available?"true":"false")
       <<",\"shared_movie_frames\":"<<shared_movie_frames
       <<",\"shared_movie_cpu_bytes_avoided\":"<<shared_movie_cpu_bytes_avoided
       <<",\"image_read_us\":"<<image_read_us
       <<",\"image_decode_us\":"<<image_decode_us
       <<",\"image_copy_us\":"<<image_copy_us
       <<",\"image_patch_us\":"<<image_patch_us
       <<",\"image_patch_hashes\":"<<image_patch_hashes
       <<",\"image_native_png_hits\":"<<image_native_png_hits
       <<",\"image_native_png_fallbacks\":"<<image_native_png_fallbacks
       <<",\"image_native_png_us\":"<<image_native_png_us
       <<",\"image_native_png_rgba_bytes\":"<<image_native_png_rgba_bytes
       <<",\"image_bridge_copy_bytes_avoided\":"<<image_bridge_copy_bytes_avoided
       <<",\"screen_texture\":"<<(presentation.screen.get()?"true":"false")
       <<",\"screen_dirty\":"<<(presentation.screen.dirty()?"true":"false")
       <<",\"screen_uploads\":"<<presentation.screen.uploads
       <<",\"screen_creations\":"<<presentation.screen.creations
       <<",\"screen_pixels\":"<<(detailed?majiro::android_host::pixel_stats(screen_frame()):"null")
       <<",\"movie_surface_active\":"<<(movie_surface_active?"true":"false")
       <<",\"movie_clear_background\":"<<(movie_clear_background?"true":"false")
       <<",\"movie_sequence\":"<<movie_sequence
       <<",\"movie_uploads\":"<<presentation.movie.uploads
       <<",\"movie_creations\":"<<presentation.movie.creations
       <<",\"movie_pixels\":"<<(detailed?majiro::android_host::pixel_stats(movie_frame()):"null")
       <<",\"attempts\":"<<presentation.attempts<<",\"presented\":"<<presentation.presented
       <<",\"failures\":"<<presentation.failures
       <<",\"device_resets\":"<<presentation.device_resets
       <<",\"target_resets\":"<<presentation.target_resets
       <<",\"foregrounds\":"<<presentation.foregrounds
       <<",\"last_event\":"<<json_string(presentation.last_event)
       <<",\"last_error\":"<<json_string(presentation.last_error)<<"}";
    return out.str();
}

std::string frame_timings(bool start) {
    capture_timings=start;
    lua_getglobal(lua,"PLAYER_PHASE_TIMING");
    if(lua_isfunction(lua,-1)){
        lua_pushboolean(lua,start);
        check_lua(lua,lua_pcall(lua,1,0,0));
    }else lua_pop(lua,1);
    if(start){
        changed_frames.clear();changed_frames.reserve(frame_timing_limit);
        changed_gpu_frames.clear();changed_gpu_frames.reserve(frame_timing_limit);
        previous_gpu_sample.reset();
        tick_timings.clear();tick_timings.reserve(tick_timing_limit);
        cpu_present_durations.clear();cpu_present_durations.reserve(frame_timing_limit);
        egl_swap_durations.clear();egl_swap_durations.reserve(frame_timing_limit);
        dropped_frames=0;dropped_ticks=0;dropped_cpu_presents=0;
        dropped_gpu_frames=0;dropped_egl_swaps=0;
        presentation.cpu_present_timing=[](uint64_t duration_us){
            if(cpu_present_durations.size()<frame_timing_limit)cpu_present_durations.push_back(duration_us);
            else ++dropped_cpu_presents;
        };
        presentation.resident.swap_timing=[](uint64_t duration_us){
            if(egl_swap_durations.size()<frame_timing_limit)egl_swap_durations.push_back(duration_us);
            else ++dropped_egl_swaps;
        };
        timing_start=SDL_GetPerformanceCounter();
        timespec monotonic{};clock_gettime(CLOCK_MONOTONIC,&monotonic);
        timing_start_monotonic_us=uint64_t(monotonic.tv_sec)*1000000+uint64_t(monotonic.tv_nsec)/1000;
        return "{\"active\":true,\"start_monotonic_us\":"+std::to_string(timing_start_monotonic_us)+"}";
    }
    presentation.cpu_present_timing=nullptr;
    presentation.resident.swap_timing=nullptr;
    previous_gpu_sample.reset();
    int vsync=0;
    const bool vsync_available=SDL_GetRenderVSync(renderer,&vsync);
    auto* render_window=SDL_GetRenderWindow(renderer);
    const auto* mode=render_window?SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(render_window)):nullptr;
    std::ostringstream out;
    out<<"{\"active\":false,\"elapsed_us\":"<<(timing_start?elapsed_us(timing_start):0)
       <<",\"start_monotonic_us\":"<<timing_start_monotonic_us
       <<",\"dropped_frames\":"<<dropped_frames<<",\"dropped_ticks\":"<<dropped_ticks
       <<",\"dropped_cpu_presents\":"<<dropped_cpu_presents
       <<",\"dropped_gpu_frames\":"<<dropped_gpu_frames<<",\"dropped_egl_swaps\":"<<dropped_egl_swaps
       <<",\"vsync_request_ok\":"<<(vsync_request_ok?"true":"false")
       <<",\"render_vsync\":"<<(vsync_available?std::to_string(vsync):"null")
       <<",\"display_refresh_hz\":"<<(mode&&mode->refresh_rate>0?std::to_string(mode->refresh_rate):"null")
       <<",\"cpu_present_durations_us\":[";
    for(size_t i=0;i<cpu_present_durations.size();++i)
        out<<(i?",":"")<<cpu_present_durations[i];
    out<<"],\"egl_swap_durations_us\":[";
    for(size_t i=0;i<egl_swap_durations.size();++i)
        out<<(i?",":"")<<egl_swap_durations[i];
    out<<"],\"changed_cpu_frames_us\":[";
    for(size_t i=0;i<changed_frames.size();++i)
        out<<(i?",":"")<<changed_frames[i].timestamp_us;
    out<<"],\"black_cpu_frames_us\":[";
    bool first=true;
    for(const auto& frame:changed_frames)if(frame.black){
        out<<(first?"":",")<<frame.timestamp_us;first=false;
    }
    out<<"],\"changed_gpu_frames_us\":[";
    for(size_t i=0;i<changed_gpu_frames.size();++i)
        out<<(i?",":"")<<changed_gpu_frames[i].timestamp_us;
    const auto write_gpu_black=[&](std::optional<bool> classification){
        bool first=true;
        for(const auto& frame:changed_gpu_frames)if(frame.black==classification){
            out<<(first?"":",")<<frame.timestamp_us;first=false;
        }
    };
    out<<"],\"black_gpu_frames_us\":[";write_gpu_black(true);
    out<<"],\"unknown_black_gpu_frames_us\":[";write_gpu_black(std::nullopt);
    out<<"],\"tick_fields\":[\"timestamp_us\",\"duration_us\",\"steps\"],\"ticks\":[";
    for(size_t i=0;i<tick_timings.size();++i){
        const auto& tick=tick_timings[i];
        out<<(i?",":"")<<"["<<tick.timestamp_us<<","<<tick.duration_us<<","<<tick.steps<<"]";
    }
    out<<"],\"tick_phase_fields\":[";
    for(size_t i=0;i<tick_phase_names.size();++i)out<<(i?",":"")<<json_string(tick_phase_names[i]);
    out<<"],\"tick_phases_us\":[";
    for(size_t i=0;i<tick_timings.size();++i){
        out<<(i?",":"")<<"[";
        for(size_t j=0;j<tick_phase_names.size();++j)out<<(j?",":"")<<tick_timings[i].phases[j];
        out<<"]";
    }
    out<<"]}";
    return out.str();
}

void sample_gpu_frame(const majiro::render::DisplayList& list){
    if(!capture_timings)return;
    const auto timestamp=elapsed_us(timing_start);
    if(previous_gpu_sample&&majiro::render::same_display_inputs(*previous_gpu_sample,list))return;
    if(changed_gpu_frames.size()>=frame_timing_limit){++dropped_gpu_frames;return;}
    changed_gpu_frames.push_back({timestamp,majiro::render::display_black(list)});
    previous_gpu_sample=list;
}

void schedule_presentation(std::function<void()> draw){
    if(!logic_executor||logic_executor->is_owner()){
        // Explicit owner-side PSP/debug presentations complete synchronously.
        frame_presenter.drain();draw();return;
    }
    auto publish=[draw=std::move(draw)]()mutable{
        if(async_presenter){frame_presenter.submit(std::move(draw));frame_presenter.drain();}else draw();
    };
    logic_executor->post(std::move(publish));
}
void install_pixels() {
    majiro::pixels::Host callbacks;
    callbacks.load = [](const std::string& name,bool alpha) { return load_image(name,alpha); };
    callbacks.glyphs = [](const std::string& face, int height, const std::vector<int>& steps, const std::string& message, bool boxed) {
        auto advances=int_array(steps);
        auto family = java_string(face), text = java_string(message);
        auto mask=static_cast<jbyteArray>(env->CallStaticObjectMethod(bridge,
            method("glyphMask", "(Ljava/lang/String;I[ILjava/lang/String;Z)[B"), family, height, advances, text, boxed));
        env->DeleteLocalRef(family); env->DeleteLocalRef(text); env->DeleteLocalRef(advances); checked_java();
        if(!mask)throw std::runtime_error("glyph mask unavailable");
        auto bytes=native_bytes(mask);
        env->DeleteLocalRef(mask);
        return majiro::pixels::GlyphRaster::unpack(std::move(bytes));
    };
    auto publish_frame=[](int width,int height,majiro::render::FramePublication::Lease frame,bool comparable) {
        const bool ordinary=presentation_collection&&presentation_collection->ordinary;
        auto publish=[width,height,frame=std::move(frame),comparable,ordinary]()mutable{
            majiro::render::FramePublication::Reader next(std::move(frame));
            const auto& pixels=next.pixels();
            const bool resized=width!=screen_width||height!=screen_height;
            const bool client_resized=update_client_dimensions(width,height);
            bool changed=true;
            if(comparable&&!resized&&shared_scene_is_cpu)
                changed=presentation.screen.changed_frame(width,height,screen_pixels(),pixels);
            else presentation.screen.changed();
            // Both the displayed client and the last unzoomed view can use this
            // lease even when another raster produced exactly the same pixels.
            screen_buffer.emplace(std::move(next));
            if(!changed&&!client_resized){
                // A replaced or exposed window must redraw before its receipts.
                if(!movie_surface_active&&presentation.needs_redraw())
                    need(presentation.draw(renderer,screen_frame(),movie_frame(),true,false,movie_rect),presentation.last_error);
                return;
            }
            presentation.software();
            publish_scene_revision(true,ordinary);
            screen_width=width;screen_height=height;++screen_cpu_updates;
            if(screen_cpu_updates==1)
                debug("startup phase=first_frame elapsed_ms="+std::to_string(SDL_GetTicks()-startup_started));
            const auto started=SDL_GetPerformanceCounter();
            if(!draw_shared_movie())need(presentation.draw(renderer,screen_frame(),movie_frame(),
                !movie_surface_active||!movie_clear_background||psp_display_owned(),
                movie_surface_active&&!psp_display_owned(),movie_rect),presentation.last_error);
            present_time_us+=elapsed_us(started);
            if(capture_timings){
                previous_gpu_sample.reset();
                if(changed_frames.size()<frame_timing_limit){
                    const auto timestamp=elapsed_us(timing_start);
                    bool black=true;
                    for(size_t i=0;black&&i<pixels.size();i+=4)
                        black=pixels[i+3]==0||(pixels[i]|pixels[i+1]|pixels[i+2])==0;
                    changed_frames.push_back({timestamp,black});
                }else ++dropped_frames;
            }
        };
        dispatch_presentation(std::move(publish));
        return true;
    };
    callbacks.present_frame=[publish_frame](int width,int height,const std::vector<uint8_t>& pixels,bool comparable){
        majiro::android_host::validate_rgba(width,height,pixels);
        return publish_frame(width,height,frame_publication.copy(pixels),comparable);
    };
    callbacks.present_owned_frame=[publish_frame](int width,int height,std::vector<uint8_t>& pixels,bool comparable){
        majiro::android_host::validate_rgba(width,height,pixels);
        return publish_frame(width,height,frame_publication.transfer(pixels),comparable);
    };
    callbacks.present_shared_view=[publish_frame](int width,int height,std::vector<uint8_t>& pixels,bool comparable){
        majiro::android_host::validate_rgba(width,height,pixels);
        auto frame=frame_publication.transfer(pixels);
        // Alias the slot so a queued, replaced or already displayed frame
        // cannot be recycled while screen_view can still read its borders.
        std::shared_ptr<const std::vector<uint8_t>> snapshot(frame,&frame->pixels);
        publish_frame(width,height,std::move(frame),comparable);
        return snapshot;
    };
    callbacks.display_list=[](const majiro::render::DisplayList& list){
        if(movie_texture_mode||(movie_surface_active&&!movie_shared_surface))return false;
        std::set<uint64_t> textures;size_t bytes=0;
        for(const auto& draw:list.draws){
            if(textures.insert(draw.texture.identity).second)bytes+=draw.texture.rgba->size();
            if(draw.mask.rgba&&textures.insert(draw.mask.identity).second)bytes+=draw.mask.rgba->size();
        }
        if(bytes>majiro::android_host::ResidentDisplay::budget)return false;
        const bool reuse=logic_executor&&!logic_executor->is_owner();
        const bool ordinary=presentation_collection&&presentation_collection->ordinary;
        auto publish=[snapshot=list,reuse,ordinary]()mutable{
            update_client_dimensions(snapshot.width,snapshot.height);
            const auto started=SDL_GetPerformanceCounter();
            publish_scene_revision(false,ordinary);
            const auto presented_before=presentation.presented;
            const bool movie_active=movie_surface_active;
            if(movie_active||!gles3_available)presentation.retain_list(std::move(snapshot));
            if(movie_active){
                if(capture_timings)previous_gpu_sample.reset();
                if(!draw_shared_movie()){
                    // The list was already accepted on the logic thread. Its
                    // immutable textures restore this exact scene even after
                    // an EGL reset, without touching live portable pages.
                    auto recovered=std::make_shared<majiro::render::FramePublication::Frame>();
                    const auto& scene=presentation.retained_list();
                    recovered->pixels=majiro::render::materialize(scene);
                    screen_buffer.emplace(std::move(recovered));
                    screen_width=scene.width;screen_height=scene.height;++screen_cpu_updates;
                    shared_scene_is_cpu=true;++shared_scene_epoch;
                    presentation.software();presentation.screen.changed();
                    refresh_movie_frame(true);
                    need(presentation.draw(renderer,screen_frame(),movie_frame(),
                        !movie_clear_background||psp_display_owned(),
                        movie_surface_active&&!psp_display_owned(),movie_rect),presentation.last_error);
                }
            }else if(!gles3_available||!presentation.submit_list(renderer,std::move(snapshot),reuse&&!psp_display_owned())){
                presentation.fallback_list();
                // A queued pre-reset list was already demoted by the reset.
                // Only a real submit failure should cancel a pending restore.
                if(gles3_available||!backend_restore)force_cpu_backend=true;
                need(presentation.draw(renderer,screen_frame(),movie_frame(),true,false,movie_rect),presentation.last_error);
                if(capture_timings)previous_gpu_sample.reset();
            }else if(capture_timings&&presentation.presented!=presented_before){
                sample_gpu_frame(presentation.retained_list());
            }
            present_time_us+=elapsed_us(started);
        };
        dispatch_presentation(std::move(publish));
        return true;
    };
    callbacks.png = [](const std::string& path, int w, int h, const std::vector<uint8_t>& pixels) {
        std::vector<jint> values(size_t(w) * h);
        for (size_t i = 0; i < values.size(); ++i)
            values[i] = jint(uint32_t(pixels[i * 4 + 3]) << 24 | uint32_t(pixels[i * 4]) << 16
                            | uint32_t(pixels[i * 4 + 1]) << 8 | pixels[i * 4 + 2]);
        auto array=int_array(values);
        auto name = java_string(path);
        env->CallStaticVoidMethod(bridge, method("savePng", "(Ljava/lang/String;II[I)V"), name, w, h, array);
        env->DeleteLocalRef(name); env->DeleteLocalRef(array); checked_java();
    };
    callbacks.platform = [](const std::string& request) {
        if (request.rfind("font_dialog", 0) == 0) return std::string("OK cancelled");
        if (request.rfind("fontfile ", 0) == 0) throw std::runtime_error("private font provider not configured");
        auto input = java_string(request);
        auto output = static_cast<jstring>(env->CallStaticObjectMethod(
            bridge, method("storage", "(Ljava/lang/String;)Ljava/lang/String;"), input));
        env->DeleteLocalRef(input); checked_java();
        auto result = native_string(output); env->DeleteLocalRef(output); return result;
    };
    majiro::pixels::install(std::move(callbacks));
}
void schedule_presentation_with_receipt(std::function<void()> draw,std::function<void()> receipt,bool overlap) {
    if(!logic_executor||logic_executor->is_owner()){
        frame_presenter.drain();
        if(draw)draw();
        frame_presenter.acknowledge(std::move(receipt));
        return;
    }
    logic_executor->post([draw=std::move(draw),receipt=std::move(receipt),overlap]()mutable{
        if(!async_presenter){
            if(draw)draw();
            receipt();
            return;
        }
        if(draw){
            if(overlap)frame_presenter.submit_latest(std::move(draw));
            else frame_presenter.submit(std::move(draw));
        }
        frame_presenter.acknowledge(std::move(receipt));
        if(!overlap)frame_presenter.drain();
    });
}
void dispatch_presentation(std::function<void()> draw) {
    if(presentation_collection&&logic_executor&&!logic_executor->is_owner()){
        presentation_collection->draws.push_back(std::move(draw));return;
    }
    schedule_presentation(std::move(draw));
}
void write_debug_java(const std::string& text,bool last_run) {
    if(!env||!bridge)return;
    auto message=java_string(text);
    env->CallStaticVoidMethod(bridge,method("debugLog","(Ljava/lang/String;)V"),message);
    env->DeleteLocalRef(message);checked_java();
    if(last_run){
        auto value=java_string(text);
        env->CallStaticVoidMethod(bridge,method("debug","(Ljava/lang/String;)V"),value);
        env->DeleteLocalRef(value);checked_java();last_run_written=true;
    }
}
void debug_sync(const std::string& text) {
    __android_log_print(ANDROID_LOG_INFO,"MajiroPlayer","%s",text.c_str());
    write_debug_java(text,true);
}
void debug(const std::string& text) {
    const bool synchronous=text.starts_with("ERROR:")||text.starts_with("exit persistence failed:")||
        text.starts_with("pixel_error=")||text.starts_with("render_failure=")||
        text=="game finished; returning to library";
    if(synchronous){debug_sync(text);return;}
    __android_log_print(ANDROID_LOG_INFO,"MajiroPlayer","%s",text.c_str());
    if(!diagnostics_optimized){write_debug_java(text,true);return;}
    if(!diagnostic_queue||!diagnostic_queue->post(text))write_debug_java(text,false);
}
std::string json_string(const std::string& text) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
    }
    return out + '"';
}
std::string json_value(int index, unsigned depth = 0) {
    need(depth < 32, "debug result nesting limit");
    index = index > 0 ? index : lua_gettop(lua) + index + 1;
    int type = lua_type(lua, index);
    if (type == LUA_TNIL) return "null";
    if (type == LUA_TBOOLEAN) return lua_toboolean(lua, index) ? "true" : "false";
    if (type == LUA_TNUMBER) { std::ostringstream out; out.precision(17); out << lua_tonumber(lua, index); return out.str(); }
    if (type == LUA_TSTRING) return json_string(argument(lua, index));
    need(type == LUA_TTABLE, "unsupported debug value");
    size_t length = lua_objlen(lua, index);
    bool array = length != 0;
    if (array) {
        lua_pushnil(lua);
        while (lua_next(lua, index)) {
            if (!lua_isnumber(lua, -2) || lua_tonumber(lua, -2) < 1 || lua_tonumber(lua, -2) > length)
                array = false;
            lua_pop(lua, 1);
        }
    }
    std::string out = array ? "[" : "{";
    bool first = true;
    if (array) {
        for (size_t i = 1; i <= length; ++i) {
            if (!first) out += ','; first = false;
            lua_rawgeti(lua, index, int(i)); out += json_value(-1, depth + 1); lua_pop(lua, 1);
        }
    } else {
        lua_pushnil(lua);
        while (lua_next(lua, index)) {
            if (!first) out += ','; first = false;
            std::string name;
            if (lua_type(lua, -2) == LUA_TNUMBER) name = std::to_string(static_cast<long long>(lua_tonumber(lua, -2)));
            else name = argument(lua, -2);
            out += json_string(name) + ':' + json_value(-1, depth + 1); lua_pop(lua, 1);
        }
    }
    return out + (array ? "]" : "}");
}
void start_debug_server() {
#ifdef MAJIRO_DEBUG_BRIDGE
    debug_socket = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    need(debug_socket >= 0, "debug socket unavailable");
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    const auto name=majiro::android_host::socket_name(application_id);
    need(name.size()+1<=sizeof(address.sun_path),"debug socket name too long");
    std::memcpy(address.sun_path+1,name.data(),name.size());
    if(bind(debug_socket,reinterpret_cast<sockaddr*>(&address),
            offsetof(sockaddr_un,sun_path)+1+name.size())!=0||listen(debug_socket,4)!=0){
        auto message=std::string("debug socket bind/listen failed: ")+name+": "+std::strerror(errno);
        close(debug_socket);debug_socket=-1;throw std::runtime_error(message);
    }
    debug("debug_socket="+name+" application_id="+application_id);
#endif
}
void debug_poll(float& x, float& y, int& buttons, std::vector<int>& pressed) {
    if (debug_socket < 0) return;
    while (true) {
        int client = accept4(debug_socket, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0) break;
        ucred peer{}; socklen_t length = sizeof(peer);
        if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0
                || (peer.uid != 0 && peer.uid != 2000 && peer.uid != getuid())) { close(client); continue; }
        debug_clients.push_back({client, {}});
    }
    for (size_t i = 0; i < debug_clients.size();) {
        auto& client = debug_clients[i]; char buffer[512];
        auto got = recv(client.descriptor, buffer, sizeof(buffer), MSG_DONTWAIT);
        if (got > 0) client.command.append(buffer, static_cast<size_t>(got));
        if (got == 0 || client.command.size() > 4096) {
            close(client.descriptor); debug_clients.erase(debug_clients.begin() + i); continue;
        }
        auto end = client.command.find('\n');
        if (end == std::string::npos) { ++i; continue; }
        std::istringstream in(client.command.substr(0, end)); std::string command; in >> command;
        std::string response;
        if(command=="RENDER_STATS"){
            response=render_stats();
        } else if(command=="RENDER_COUNTERS"){
            response=render_stats(false);
        } else if(command=="FRAME_TIMINGS"){
            std::string mode;in>>mode;need(mode=="start"||mode=="stop","invalid frame timings mode");
            response=frame_timings(mode=="start");
        } else if(command=="RENDER_BACKEND"){
            std::string backend;in>>backend;need(backend=="cpu"||backend=="gpu","invalid backend");
            backend_restore.reset();
            majiro::pixels::display_lists(backend=="gpu");gpu_backend=backend=="gpu";
            response="{\"backend\":"+json_string(backend)+"}";
        } else if(command=="COLLECT"){
            auto before=lua_gc(lua,LUA_GCCOUNT,0);
            lua_gc(lua,LUA_GCCOLLECT,0);
            response="{\"before_kib\":"+std::to_string(before)+
                ",\"after_kib\":"+std::to_string(lua_gc(lua,LUA_GCCOUNT,0))+"}";
        } else if (command == "STATUS") {
            lua_getglobal(lua, "PLAYER_STATUS");
            check_lua(lua,lua_pcall(lua,0,1,0));
            response = json_value(-1); lua_pop(lua, 1);
        } else if(command=="VARIABLE"){
            uint64_t hash;need(bool(in>>hash)&&hash<=0xffffffffu,"invalid variable hash");
            lua_getglobal(lua,"PLAYER_VARIABLE");lua_pushnumber(lua,double(hash));
            check_lua(lua,lua_pcall(lua,1,1,0));
            response=json_value(-1);lua_pop(lua,1);
        } else if(command=="RUNTIME_TRACE"||command=="RUNTIME_JIT"||command=="RUNTIME_PROFILE"||command=="MJO_PROFILE"){
            std::string mode;need(bool(in>>mode),"runtime diagnostic mode missing");
            if(command!="RUNTIME_JIT")need(mode=="start"||mode=="stop","invalid runtime diagnostic mode");
            else need(mode=="default"||mode=="4096"||mode=="8192"||mode=="area8192"||mode=="off","invalid JIT diagnostic mode");
            lua_getglobal(lua,command=="RUNTIME_TRACE"?"PLAYER_RUNTIME_TRACE":
                command=="RUNTIME_PROFILE"?"PLAYER_RUNTIME_PROFILE":
                command=="MJO_PROFILE"?"PLAYER_MJO_PROFILE":"PLAYER_RUNTIME_JIT");
            lua_pushlstring(lua,mode.data(),mode.size());
            if(command=="RUNTIME_PROFILE"){
                logic_executor->run([]{
                    check_lua(lua,lua_pcall(lua,1,1,0));
                });
            }else check_lua(lua,lua_pcall(lua,1,1,0));
            response=json_value(-1);lua_pop(lua,1);
        } else if (command == "CLICK") {
            int bit; need(bool(in >> x >> y >> bit) && bit >= 1 && bit <= 3, "invalid debug input");
            buttons |= bit; response = "{\"accepted\":true}";
        } else if (command == "MOVE") {
            need(bool(in >> x >> y), "invalid debug pointer"); response = "{\"accepted\":true}";
        } else if (command == "KEY") {
            int code, down; need(bool(in >> code >> down), "invalid debug key");
            if (down && !key_down[code]) pressed.push_back(code);
            key_down[code] = down != 0; response = "{\"accepted\":true}";
            if(capture_timings)response="{\"accepted\":true,\"timestamp_us\":"+std::to_string(elapsed_us(timing_start))+"}";
        } else response = "{\"error\":\"unsupported debug command\"}";
        response += '\n';
        fcntl(client.descriptor, F_SETFL, fcntl(client.descriptor, F_GETFL, 0) & ~O_NONBLOCK);
        timeval timeout{2, 0};
        setsockopt(client.descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        size_t sent = 0;
        while (sent < response.size()) {
            auto count = send(client.descriptor, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
            if (count <= 0) break;
            sent += size_t(count);
        }
        close(client.descriptor); debug_clients.erase(debug_clients.begin() + i);
    }
}
}

extern "C" JNIEXPORT void JNICALL
Java_org_majiro_player_GameBridge_nativeWake(JNIEnv*,jclass,jboolean display_frame) {
    const auto type=host_event_type.load();
    if(!type)return;
    SDL_Event event{};
    event.type=type;
    event.user.code=display_frame?1:0;
    SDL_PushEvent(&event);
}

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char** argv) {
    SDL_Window* window = nullptr;
    bool run_failed=false;
    last_run_written=false;
    try {
        perf_frequency=SDL_GetPerformanceFrequency();
        env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        need(env!=nullptr,"SDL owner JNI environment unavailable");
        initialize_jni();
        auto activity=required_java(SDL_GetAndroidActivity(),"SDL activity unavailable");
        auto activity_class=required_java(env->GetObjectClass(static_cast<jobject>(activity)),"SDL activity class unavailable");
        auto package_method=required_java(env->GetMethodID(activity_class,"getPackageName","()Ljava/lang/String;"),"package method unavailable");
        auto package=static_cast<jstring>(env->CallObjectMethod(static_cast<jobject>(activity),package_method));
        checked_java();application_id=native_string(package);env->DeleteLocalRef(package);
        need(!application_id.empty(),"Android application id unavailable");
        auto loader_method=required_java(env->GetMethodID(activity_class,"getClassLoader","()Ljava/lang/ClassLoader;"),"class loader method unavailable");
        auto loader=required_java(env->CallObjectMethod(static_cast<jobject>(activity),loader_method),"class loader unavailable");
        auto loader_class=required_java(env->FindClass("java/lang/ClassLoader"),"ClassLoader unavailable");
        auto load_class=required_java(env->GetMethodID(loader_class,"loadClass","(Ljava/lang/String;)Ljava/lang/Class;"),"loadClass unavailable");
        auto class_name=required_java(env->NewStringUTF("org.majiro.player.GameBridge"),"bridge class name unavailable");
        bridge = static_cast<jclass>(global_reference(env->CallObjectMethod(loader, load_class, class_name)));
        if(diagnostics_optimized){
            diagnostic_queue=std::make_unique<DiagnosticQueue>();
            diagnostic_queue->start(java_vm,[](const std::string& text){
                auto message=java_string(text);
                env->CallStaticVoidMethod(bridge,method("debugLog","(Ljava/lang/String;)V"),message);
                env->DeleteLocalRef(message);checked_java();
            });
        }
        env->DeleteLocalRef(class_name); env->DeleteLocalRef(loader_class); env->DeleteLocalRef(loader);
        env->DeleteLocalRef(activity_class); env->DeleteLocalRef(static_cast<jobject>(activity));
        root_uri = argc > 1 ? argv[1] : "";
        if(argc>2&&argv[2]&&argv[2][0])root_uri+="\n"+std::string(argv[2]);
        SDL_SetHint(SDL_HINT_ANDROID_ALLOW_RECREATE_ACTIVITY,"1");
        // Dispatch native touch and pen exactly once, without SDL synthesizing
        // a second input stream that can steal pointer ownership.
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS,"0");
        SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS,"0");
        SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS,"0");
        SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS,"0");
        // MediaPlayer and ijkplayer own audio playback.
        need(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD), SDL_GetError());
        const char* pipeline_setting=std::getenv("MAJIRO_ASYNC_PRESENTER");
        async_presenter=!pipeline_setting||std::strcmp(pipeline_setting,"0")!=0;
        window = SDL_CreateWindow("majiro模拟器", 1280, 720, SDL_WINDOW_FULLSCREEN);
        need(window != nullptr, SDL_GetError());
        renderer = SDL_CreateRenderer(window, "opengles2");
        if(!renderer)renderer=SDL_CreateRenderer(window,nullptr);
        need(renderer != nullptr, SDL_GetError());
        vsync_request_ok=SDL_SetRenderVSync(renderer, 1);
        draw_startup_splash(renderer);
        startup_started=SDL_GetTicks();
        lua = luaL_newstate(); need(lua != nullptr, "Lua allocation failed"); luaL_openlibs(lua);
        lua_memory.configure(lua);
        initialize_sources(); install_pixels(); host_functions();
        debug("startup phase=sources elapsed_ms="+std::to_string(SDL_GetTicks()-startup_started));
        began = SDL_GetTicks(); clock_adjust = 0;
        auto boot = java_read("runtime/player_boot.lua", true);
        execute(std::string(boot.begin(), boot.end()), "player_boot", 0);
        lua_memory.settled(lua,SDL_GetTicks());
        start_debug_server();
        logic_executor=std::make_unique<majiro::OwnerExecutor>();
        lua_getglobal(lua, "PLAYER_SIZE");check_lua(lua,lua_pcall(lua,0,2,0));
        int logical_w = int(lua_tonumber(lua, -2)), logical_h = int(lua_tonumber(lua, -1)); lua_pop(lua, 2);
        const auto requested_cache=env->CallStaticLongMethod(bridge,
            method("imageCacheBudgetBytes","(II)J"),logical_w,logical_h);checked_java();
        image_cache_budget=size_t(std::clamp<jlong>(requested_cache,
            64LL*1024*1024,256LL*1024*1024));
        trim_image_cache("");
        SDL_SetRenderLogicalPresentation(renderer, logical_w, logical_h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        bool quit = false, paused = false; float x = float(logical_w / 2), y = float(logical_h / 2);
        uint64_t paused_at = 0;
        int held = 0; uint64_t last_debug = 0; uint16_t last_media_error_sequence = 0;
        lua_newtable(lua);
        auto input_subtable=[&](const char* name){
            lua_newtable(lua);lua_pushvalue(lua,-1);const int ref=luaL_ref(lua,LUA_REGISTRYINDEX);
            lua_setfield(lua,-2,name);return ref;
        };
        const int controller_event_ref=input_subtable("psp_controller");
        const int down_event_ref=input_subtable("down");
        const int pressed_event_ref=input_subtable("pressed");
        const int input_event_ref=luaL_ref(lua,LUA_REGISTRYINDEX);
        auto clear_input_table=[&](int ref){
            lua_rawgeti(lua,LUA_REGISTRYINDEX,ref);
            lua_pushnil(lua);
            while(lua_next(lua,-2)!=0){
                lua_pop(lua,1);lua_pushvalue(lua,-1);lua_pushnil(lua);lua_settable(lua,-4);
            }
            lua_pop(lua,1);
        };
        event_wait=std::make_unique<majiro::android_host::EventWait>();
        const auto host_event=SDL_RegisterEvents(1);
        need(host_event!=0,SDL_GetError());
        host_event_type=host_event;
        bool animating=false,awaiting_display=false;
        Uint64 display_deadline=0;
        majiro::android_host::DirectPointer direct_pointer;
        while (!quit) {
            const bool was_paused=paused;
            event_wait->before_poll();
            SDL_Event event; int buttons = 0,input_activity=0;
            std::vector<int> pressed;
            bool host_wake=false,display_frame=false;
            while (SDL_PollEvent(&event)) {
                if(event.type==host_event){
                    if(event.user.code==1)display_frame=true;else host_wake=true;
                    continue;
                }
                if((event.type==SDL_EVENT_MOUSE_MOTION&&(event.motion.which==SDL_TOUCH_MOUSEID||event.motion.which==SDL_PEN_MOUSEID))||
                   ((event.type==SDL_EVENT_MOUSE_BUTTON_DOWN||event.type==SDL_EVENT_MOUSE_BUTTON_UP)&&
                    (event.button.which==SDL_TOUCH_MOUSEID||event.button.which==SDL_PEN_MOUSEID)))continue;
                if(event.type==SDL_EVENT_KEY_DOWN||event.type==SDL_EVENT_MOUSE_BUTTON_DOWN||
                   event.type==SDL_EVENT_MOUSE_WHEEL)++input_activity;
                if(event.type==SDL_EVENT_RENDER_DEVICE_RESET||event.type==SDL_EVENT_RENDER_TARGETS_RESET){
                    if(!event.render.windowID||event.render.windowID==SDL_GetWindowID(window)){
                        reset_presentation(event.type);debug("render_reset="+presentation.last_event);
                    }
                }else if(event.type==SDL_EVENT_RENDER_DEVICE_LOST){
                    if(!event.render.windowID||event.render.windowID==SDL_GetWindowID(window))
                        throw std::runtime_error("SDL renderer device permanently lost; restart this game session");
                }else if(event.type==SDL_EVENT_WINDOW_EXPOSED||event.type==SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED){
                    if(event.window.windowID==SDL_GetWindowID(window)){presentation.redraw();++shared_scene_epoch;}
                }
                SDL_ConvertEventToRenderCoordinates(renderer, &event);
                // Hit-test in the same logical viewport used by SDL above.
                // GPU lists can restore a 960x544 scene after a 480x272
                // movie without replacing the last CPU framebuffer.
                int pointer_width=logical_w,pointer_height=logical_h;
                if(event.type==SDL_EVENT_FINGER_DOWN||event.type==SDL_EVENT_PEN_DOWN||
                        event.type==SDL_EVENT_MOUSE_BUTTON_DOWN){
                    SDL_RendererLogicalPresentation mode;
                    need(SDL_GetRenderLogicalPresentation(renderer,&pointer_width,&pointer_height,&mode),SDL_GetError());
                    if(mode==SDL_LOGICAL_PRESENTATION_DISABLED)
                        need(SDL_GetRenderOutputSize(renderer,&pointer_width,&pointer_height),SDL_GetError());
                }
                if (event.type == SDL_EVENT_QUIT) quit = true;
                else if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
                    render_paused=true;
                    if(!paused)logic_executor->run([]{
                        env=static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
                        need(env!=nullptr,"logic thread JNI attachment failed");
                        lua_getglobal(lua,"PLAYER_SUSPEND");
                        if(lua_isfunction(lua,-1)){
                            check_lua(lua,lua_pcall(lua,0,0,0));
                        }else lua_pop(lua,1);
                    });
                    if (!paused) paused_at = SDL_GetTicks();
                    paused = true; held = 0;
                    direct_pointer.cancel();
                    key_down.clear();physical_keys.clear();buttons=0;pressed.clear();input_activity=0;
                    psp_input_focused=false;
                } else if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
                    if (paused) began += SDL_GetTicks() - paused_at;
                    paused = false;render_paused=false;psp_input_focused=true;
                    reset_presentation(SDL_EVENT_DID_ENTER_FOREGROUND);
                }
                else if(event.type==SDL_EVENT_WINDOW_FOCUS_LOST){
                    direct_pointer.cancel();
                    key_down.clear();physical_keys.clear();held=0;buttons=0;pressed.clear();
                    psp_input_focused=false;
                }
                else if(event.type==SDL_EVENT_WINDOW_FOCUS_GAINED){psp_input_focused=true;}
                else if(!paused&&psp_input_focused&&(event.type==SDL_EVENT_FINGER_DOWN||
                        event.type==SDL_EVENT_FINGER_MOTION||event.type==SDL_EVENT_FINGER_UP||
                        event.type==SDL_EVENT_FINGER_CANCELED)){
                    const auto& touch=event.tfinger;
                    if(touch.touchID==SDL_MOUSE_TOUCHID||touch.touchID==SDL_PEN_TOUCHID)continue;
                    if(touch.windowID&&touch.windowID!=SDL_GetWindowID(window))continue;
                    if(event.type==SDL_EVENT_FINGER_DOWN){
                        if(direct_pointer.down(1,touch.touchID,touch.fingerID,touch.x,touch.y,
                                pointer_width,pointer_height)){
                            x=touch.x;y=touch.y;buttons|=1;++input_activity;
                        }
                    }else if(event.type==SDL_EVENT_FINGER_MOTION){
                        if(direct_pointer.owns(1,touch.touchID,touch.fingerID)){x=touch.x;y=touch.y;}
                    }else direct_pointer.up(1,touch.touchID,touch.fingerID);
                }
                else if(!paused&&psp_input_focused&&(event.type==SDL_EVENT_PEN_DOWN||event.type==SDL_EVENT_PEN_UP)){
                    const auto& pen=event.ptouch;
                    if(pen.windowID&&pen.windowID!=SDL_GetWindowID(window))continue;
                    if(event.type==SDL_EVENT_PEN_DOWN){
                        if(direct_pointer.down(2,pen.which,0,pen.x,pen.y,
                                pointer_width,pointer_height)){
                            x=pen.x;y=pen.y;buttons|=1;++input_activity;
                        }
                    }else direct_pointer.up(2,pen.which,0);
                }
                else if(!paused&&psp_input_focused&&event.type==SDL_EVENT_PEN_MOTION){
                    const auto& pen=event.pmotion;
                    if((!pen.windowID||pen.windowID==SDL_GetWindowID(window))&&
                            (direct_pointer.owns(2,pen.which,0)||!direct_pointer.active())){x=pen.x;y=pen.y;}
                }
                else if(event.type==SDL_EVENT_PEN_PROXIMITY_OUT){
                    direct_pointer.up(2,event.pproximity.which,0);
                }
                else if (!paused && event.type == SDL_EVENT_MOUSE_MOTION) { x = event.motion.x; y = event.motion.y; }
                else if (!paused && event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    if(!majiro::android_host::DirectPointer::inside(event.button.x,event.button.y,
                            pointer_width,pointer_height))continue;
                    x = event.button.x; y = event.button.y;
                    int bit = event.button.button == SDL_BUTTON_RIGHT ? 2 :
                        event.button.button == SDL_BUTTON_LEFT ? 1 :
                        event.button.button == SDL_BUTTON_MIDDLE ? 4 : 0;
                    buttons |= bit; held |= bit;
                } else if (!paused && event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    int bit = event.button.button == SDL_BUTTON_RIGHT ? 2 :
                        event.button.button == SDL_BUTTON_LEFT ? 1 :
                        event.button.button == SDL_BUTTON_MIDDLE ? 4 : 0; held &= ~bit;
                } else if (!paused && event.type == SDL_EVENT_MOUSE_WHEEL) {
                    const float delta=event.wheel.direction==SDL_MOUSEWHEEL_FLIPPED
                        ?-event.wheel.y:event.wheel.y;
                    // Original WM_MOUSEWHEEL feeds the PageUp/PageDown slots.
                    if(delta!=0)pressed.push_back(delta>0?33:34);
                } else if (!paused && (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)) {
                    bool down=event.type==SDL_EVENT_KEY_DOWN;
                    int code=0;
                    auto key=event.key.key;
                    // A held OS key may emit repeat DOWN after focus returns.
                    // Only a fresh physical/touch DOWN can reacquire ownership.
                    if(down&&(!psp_input_focused||event.key.repeat))continue;
                    if(key==SDLK_AC_BACK&&down)buttons|=2;
                    else if(key>='a'&&key<='z')code=int(key-'a'+'A');
                    else if(key>='0'&&key<='9')code=int(key);
                    else switch(key){
                        case SDLK_RETURN:code=13;break;case SDLK_ESCAPE:code=27;break;
                        case SDLK_SPACE:code=32;break;case SDLK_BACKSPACE:code=8;break;
                        case SDLK_TAB:code=9;break;case SDLK_UP:code=38;break;case SDLK_DOWN:code=40;break;
                        case SDLK_LEFT:code=37;break;case SDLK_RIGHT:code=39;break;
                        case SDLK_PAGEUP:code=33;break;case SDLK_PAGEDOWN:code=34;break;
                        case SDLK_LCTRL:case SDLK_RCTRL:code=17;break;
                        case SDLK_LSHIFT:case SDLK_RSHIFT:code=16;break;
                        case SDLK_LALT:case SDLK_RALT:code=18;break;
                        case SDLK_CAPSLOCK:code=20;break;
                        default:break;
                    }
                    if(code){
                        const bool was=key_down[code];
                        if(down)physical_keys[int(key)]=code;else physical_keys.erase(int(key));
                        bool held_key=false;
                        for(const auto& physical:physical_keys)if(physical.second==code){held_key=true;break;}
                        key_down[code]=held_key;
                        if(down&&!was)pressed.push_back(code);
                    }
                }
            }
            if(quit)break;
            // Keep pending touchscreen actions queued until the game can poll.
            int window_command=0;
            int psp_shortcut_buttons=0;
            if(!paused){
                const auto jni_began=SDL_GetPerformanceCounter();
                const auto packed=uint64_t(env->CallStaticLongMethod(bridge,method("pollHost","()J")));
                checked_java();
                const int requested=int(packed&0xffffu);
                constexpr int redraw_request=1<<10;
                if(requested&redraw_request){presentation.redraw();++shared_scene_epoch;}
                constexpr int psp_skip_request=1<<8;
                constexpr int psp_backlog_request=1<<9;
                if(requested&psp_skip_request)psp_shortcut_buttons|=0x0008;
                if(requested&psp_backlog_request)psp_shortcut_buttons|=0x1000;
                const int keys=int((packed>>16)&0xffffu);
                window_command=int((packed>>32)&0xffffu);
                const uint16_t error_sequence=uint16_t((packed>>48)&0xffffu);
                buttons|=requested&~(psp_skip_request|psp_backlog_request|redraw_request);
                const int virtual_keys[]={13,27,37,38,39,40,33,34};
                for(int index=0;index<8;++index)
                    if(keys&(1<<index))pressed.push_back(virtual_keys[index]);
                if((requested&~redraw_request)||keys||window_command)++input_activity;
                if(error_sequence!=last_media_error_sequence){
                    last_media_error_sequence=error_sequence;
                    auto media_error=static_cast<jstring>(env->CallStaticObjectMethod(
                        bridge,method("mediaError","()Ljava/lang/String;"))); checked_java();
                    if(media_error){
                        auto error=native_string(media_error);env->DeleteLocalRef(media_error);
                        throw std::runtime_error(error);
                    }
                }
                jni_time_us+=elapsed_us(jni_began);
            }
            if(cursor_warp_pending){x=cursor_warp_x;y=cursor_warp_y;cursor_warp_pending=false;}
            debug_poll(x, y, buttons, pressed);
            if (paused) {
                if(!was_paused)frame_publication.trim_idle();
                animating=false;awaiting_display=false;event_wait->wait(20);continue;
            }
            if(force_cpu_backend){
                // Provider state belongs to the logic domain. Apply owner
                // recovery requests only between ticks, after worker join.
                backend_restore.reset();
                gpu_backend=false;majiro::pixels::display_lists(false);force_cpu_backend=false;
            }
            restore_backend_after_swap();
            const auto tick_clock_ms=SDL_GetTicks();
            // The input provider must use the same client units as the SDL
            // pointer conversion, including native-size movie pages.
            int input_width=0,input_height=0;
            SDL_RendererLogicalPresentation input_mode;
            need(SDL_GetRenderLogicalPresentation(renderer,&input_width,&input_height,&input_mode),SDL_GetError());
            if(input_mode==SDL_LOGICAL_PRESENTATION_DISABLED)
                need(SDL_GetRenderOutputSize(renderer,&input_width,&input_height),SDL_GetError());
            // A display callback releases both the pending visual update and
            // the sprite sample. Keep source timers independent of the UI looper.
            const bool display_timeout=awaiting_display&&tick_clock_ms>=display_deadline;
            const bool display_ready=display_frame||display_timeout;
            if(display_frame)++display_frame_callbacks;
            if(display_timeout&&!display_frame)++display_frame_timeouts;
            if(display_ready)awaiting_display=false;
            const bool sample_animation=!animating||display_ready;
            lua_getglobal(lua, "PLAYER_TICK");
            lua_pushnumber(lua, double(tick_clock_ms - began + clock_adjust));
            lua_rawgeti(lua,LUA_REGISTRYINDEX,input_event_ref);
            number_field(lua, "x", x); number_field(lua, "y", y);
            number_field(lua,"client_width",input_width);number_field(lua,"client_height",input_height);
            number_field(lua, "buttons", buttons); number_field(lua, "held_buttons", held|(direct_pointer.active()?1:0));
            number_field(lua,"input_activity",input_activity);
            number_field(lua,"window_command",window_command);
            lua_pushboolean(lua,host_wake);lua_setfield(lua,-2,"host_wake");
            lua_pushboolean(lua,sample_animation);lua_setfield(lua,-2,"sample_animation");
            const auto controller_sample=sample_psp_controller();
            lua_rawgeti(lua,LUA_REGISTRYINDEX,controller_event_ref);
            number_field(lua,"sequence",controller_sample.sequence);
            number_field(lua,"buttons",controller_sample.buttons);
            number_field(lua,"analog_x",controller_sample.x);
            number_field(lua,"analog_y",controller_sample.y);
            number_field(lua,"poll_result",controller_sample.poll_result);
            number_field(lua,"source_flags",controller_sample.sources);
            number_field(lua,"shortcut_buttons",psp_shortcut_buttons);
            lua_setfield(lua,-2,"psp_controller");
            clear_input_table(down_event_ref);lua_rawgeti(lua,LUA_REGISTRYINDEX,down_event_ref);
            for (const auto& row : key_down) {
                lua_pushboolean(lua, row.second); lua_rawseti(lua, -2, row.first);
            }
            lua_setfield(lua, -2, "down");
            clear_input_table(pressed_event_ref);lua_rawgeti(lua,LUA_REGISTRYINDEX,pressed_event_ref);
            for (auto code : pressed) { lua_pushboolean(lua, true); lua_rawseti(lua, -2, code); }
            lua_setfield(lua, -2, "pressed");
            const auto vm_began=SDL_GetPerformanceCounter();
            const auto nested_present_before=present_time_us;
            const auto compose_before=majiro::pixels::compose_us();
            // Movie CPU fallbacks mutate provider pages. Refresh them before
            // handing Lua/pixels to the producer, never during parallel draw.
            if(async_presenter)refresh_movie_frame();
            logic_executor->run([]{
                env=static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
                need(env!=nullptr,"logic thread JNI attachment failed");
                check_lua(lua,lua_pcall(lua,2,6,0));
                if(capture_timings){
                    tick_phases.fill(0);lua_getglobal(lua,"PLAYER_TICK_PHASES");
                    if(lua_isfunction(lua,-1)){
                        check_lua(lua,lua_pcall(lua,0,1,0));
                        if(lua_istable(lua,-1))for(size_t i=0;i<tick_phase_names.size();++i)
                            tick_phases[i]=uint64_t(std::max(0.0,numeric(lua,-1,tick_phase_names[i])));
                        lua_pop(lua,1);
                    }else lua_pop(lua,1);
                }
                lua_memory.tick(lua,SDL_GetTicks());
            },[display_ready]{
                if(!async_presenter)return;
                // Immutable frame N is owned here while the worker computes
                // tick N+1. All SDL/EGL calls stay on this owner thread.
                // A lost or exposed surface needs a draw now. Present the
                // pending complete scene before replaying the retained one.
                if(display_ready||presentation.needs_redraw())frame_presenter.drain();
                const auto started=SDL_GetPerformanceCounter();
                if(!psp_display_owned()&&!draw_shared_movie())need(presentation.draw(renderer,screen_frame(),movie_frame(),
                    !movie_surface_active||!movie_clear_background,movie_surface_active,movie_rect),presentation.last_error);
                present_time_us+=elapsed_us(started);
            });
            const auto tick_us=elapsed_us(vm_began);
            if(capture_timings){
                if(tick_timings.size()<tick_timing_limit)
                    tick_timings.push_back({elapsed_us(timing_start),tick_us,uint64_t(lua_tonumber(lua,-5)),tick_phases});
                else ++dropped_ticks;
            }
            tick_wall_us+=tick_us;owner_wait_us+=logic_executor->wait_us;
            const auto active=logic_executor->run_us-std::min(logic_executor->run_us,logic_executor->wait_us);
            logic_time_us+=active;
            vm_time_us+=active-std::min(active,majiro::pixels::compose_us()-compose_before);
            const char* status=tick_status(lua);
            if(status&&std::strcmp(status,"finished")==0){
                frame_presenter.drain();
                debug("game finished; returning to library");
                lua_pop(lua,6);quit=true;break;
            }
            const auto diagnostic_interval=diagnostics_optimized?10000:1500;
            if(SDL_GetTicks()-last_debug>diagnostic_interval){
                std::ostringstream message;
                const char* script=lua_tostring(lua,-3);
                message<<"status="<<status<<" steps="<<lua_tonumber(lua,-5)
                       <<" pages="<<lua_tonumber(lua,-4)<<" script="<<(script?script:"?");
                debug(message.str()+" render="+render_stats(false));last_debug=SDL_GetTicks();
            }
            const int next_wake=int(lua_tonumber(lua,-2));
            const bool needs_display_frame=lua_toboolean(lua,-1)&&!movie_surface_active&&
                !movie_texture_mode&&!psp_display_owned();
            animating=needs_display_frame;
            ++host_ticks;
            if(next_wake<=0)++wake_zero;else if(next_wake==1)++wake_1;else if(next_wake<=4)++wake_2_4;
            else if(next_wake<=16)++wake_5_16;else ++wake_over_16;
            lua_pop(lua, 6);
            if(window_command){
                lua_getglobal(lua,"PLAYER_WINDOW_MENU_RESULT");
                check_lua(lua,lua_pcall(lua,0,1,0));
                const char* reply=lua_tostring(lua,-1);
                if(!reply){lua_pop(lua,1);throw std::runtime_error("invalid window menu result");}
                auto result=env->NewStringUTF(reply);
                env->CallStaticVoidMethod(bridge,method("reportWindowMenuResult","(Ljava/lang/String;)V"),result);
                env->DeleteLocalRef(result);checked_java();lua_pop(lua,1);
            }
            if(!async_presenter)refresh_movie_frame();
            const auto present_began=SDL_GetPerformanceCounter();
            if(!async_presenter&&!psp_display_owned()&&!draw_shared_movie()&&!presentation.draw(renderer,screen_frame(),movie_frame(),
                    !movie_surface_active||!movie_clear_background,movie_surface_active,movie_rect)){
                auto now=SDL_GetTicks();
                if(presentation.failures==1||now-last_render_error_log>=2000){
                    debug("render_failure="+presentation.last_error);
                    last_render_error_log=now;
                }
            }
            present_time_us+=elapsed_us(present_began);
            // Lua movie waits may have a distant completion deadline. Decoder
            // frame publication must still be sampled at display cadence.
            const int wake_limit=(movie_surface_active||movie_texture_mode)?8:250;
            const auto wait_began=SDL_GetPerformanceCounter();
            if(!awaiting_display&&(frame_presenter.pending()||animating)){
                env->CallStaticVoidMethod(bridge,method("requestAnimationFrame","()V"));checked_java();
                awaiting_display=true;
                // Slow displays still fit inside this fallback. Source work and
                // input can wake earlier while a display callback is pending.
                const auto display=SDL_GetDisplayForWindow(window);
                const auto* mode=SDL_GetCurrentDisplayMode(display);
                const int timeout=mode&&mode->refresh_rate>0?
                    std::clamp(int(std::ceil(1800.0/mode->refresh_rate)),25,80):50;
                display_deadline=SDL_GetTicks()+Uint64(timeout);
            }
            {
                // Lua reports a delay from the clock sampled before the tick.
                // Composition and swap can already have consumed that delay.
                const auto elapsed_ms=SDL_GetTicks()-tick_clock_ms;
                const auto delay_ms=Uint64(std::max(0,std::min(wake_limit,next_wake)));
                auto remaining=elapsed_ms<delay_ms?delay_ms-elapsed_ms:0;
                if(awaiting_display){
                    const auto current_tick=SDL_GetTicks();
                    remaining=std::min(remaining,current_tick<display_deadline?display_deadline-current_tick:0);
                }
                event_wait->wait(int(remaining));
                event_wait_us+=elapsed_us(wait_began);++event_wait_calls;
            }
        }
    } catch (const std::exception& error) {
        run_failed=true;
        std::string message = error.what();
        __android_log_print(ANDROID_LOG_ERROR, "MajiroPlayer", "%s", message.c_str());
        try { if (env && bridge) debug("ERROR: " + message); } catch (...) {}
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "majiro模拟器运行已停止", message.c_str(), window);
    }
    logic_executor.reset();
    host_event_type=0;
    event_wait.reset();
    if(lua){
        lua_getglobal(lua,"PLAYER_SHUTDOWN");
        if(lua_isfunction(lua,-1)){
            if(lua_pcall(lua,0,0,0)!=0){
                try{debug("exit persistence failed: "+lua_failure_message(lua));}catch(...){}
                lua_pop(lua,1);
            }
        }else lua_pop(lua,1);
        lua_close(lua);
    }
    lua = nullptr;
    if(!run_failed&&!last_run_written&&env&&bridge){
        try{debug_sync("game exited; returning to library");}
        catch(const std::exception& error){__android_log_print(ANDROID_LOG_ERROR,"MajiroPlayer","exit log failed: %s",error.what());}
    }
    // Lua shutdown may fail before reaching movie cleanup. Join the decoder
    // independently while the bridge and EGL share group are still alive.
    try{if(env&&bridge)movie_command("stop","",1000,false,0,-1);}
    catch(const std::exception& error){
        __android_log_print(ANDROID_LOG_ERROR,"MajiroPlayer","decoder cleanup failed: %s",error.what());
    }
    psp_display_clear();
    psp_runtime_data.reset();
    psp_vtimer_clear();
    try { psp_movie_clear(); }
    catch (const std::exception& error) {
        __android_log_print(ANDROID_LOG_ERROR, "MajiroPlayer", "movie lease cleanup failed: %s", error.what());
    }
    diagnostic_queue.reset();
    majiro::pixels::install({});
    for (const auto& source : sources) close(source.descriptor);
    sources.clear();source_order.clear(); members.clear();loose_names.clear(); clear_image_cache();png_transparency_cache.clear(); audio_cache.clear();
    image_patch_labels.clear();image_patch_label_bytes=0;
    text_snapshot.clear();text_catalog.clear();archive_text_identity.clear();archive_text_snapshot.clear();text_snapshot_ready=false;
    packaged_png_alpha.clear();
    text_bytes.clear();
    password.clear();has_password=false;key_down.clear();physical_keys.clear();cursor_warp_pending=false;
    for(const auto& entry:psp_gamepads)SDL_CloseGamepad(entry.second);
    psp_gamepads.clear();psp_controller=majiro::psp_host::Controller{};psp_input_focused=true;
    for (auto& client : debug_clients) close(client.descriptor);
    debug_clients.clear();
    if (debug_socket >= 0) close(debug_socket); debug_socket = -1;
    frame_presenter.clear();majiro::android_host::video_shared::reset_share();
    const auto retired_display=presentation.resident.shared_display();
    const auto retired_context=presentation.resident.shared_context();
    std::string ignored_retired;
    presentation.resident.with_context([]{majiro::android_host::video_shared::collect_retired();return true;},ignored_retired);
    presentation.clear();
    if(retired_context!=EGL_NO_CONTEXT)
        majiro::android_host::video_shared::retire_destroyed_context(retired_display,retired_context);
    backend_restore.reset();
    screen_buffer.reset();frame_publication.clear();
    gles3_available=false;movie_shared_surface=false;movie_shared_generation=movie_shared_disabled_generation=0;
    shared_movie_frames=shared_movie_cpu_bytes_avoided=shared_scene_revision=0;
    shared_scene_epoch=shared_drawn_scene_epoch=0;shared_scene_is_cpu=true;
    shared_drawn_movie_generation=shared_drawn_movie_sequence=0;
    image_cache_budget=64u*1024u*1024u;
    capture_timings=false;timing_start=0;
    previous_gpu_sample.reset();presentation.resident.swap_timing=nullptr;
    screen_cpu_updates=last_render_error_log=0;render_paused=false;application_id.clear();
    submitted_sequence=completed_sequence=0;gpu_backend=false;force_cpu_backend=false;
    vm_time_us=present_time_us=jni_time_us=tick_wall_us=logic_time_us=owner_wait_us=0;
    host_ticks=event_wait_us=event_wait_calls=wake_zero=wake_1=wake_2_4=wake_5_16=wake_over_16=0;
    display_frame_callbacks=display_frame_timeouts=0;
    movie_rgba={};movie_page=0;movie_sequence=-1;
    movie_texture_mode=false;movie_surface_active=false;movie_clear_background=false;
    screen_width=screen_height=0;root_uri.clear();
    translation_mode="original";
    image_patches_enabled=true;
    runtime_text_encoding="cp932";
    patch_layers.clear();
    if(script_cursor)SDL_DestroyCursor(script_cursor);script_cursor=nullptr;
    if (renderer) SDL_DestroyRenderer(renderer); renderer = nullptr;
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    if(env)release_jni();
    if(env&&bridge)env->DeleteGlobalRef(bridge);
    bridge=nullptr;env=nullptr;
    return 0;
}
