#pragma once
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <jni.h>
#include <array>
#include <climits>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "video_slot_state.hpp"

namespace majiro::android_host::video_shared {
struct Frame {
    GLuint texture = 0;
    int width = 0, height = 0, sequence = 0, generation = 0, token = 0;
    explicit operator bool() const { return texture != 0 && token != 0; }
};
namespace detail {
struct Slot {
    GLuint texture = 0;
    int width = 0, height = 0, sequence = 0;
    GLsync producer = nullptr, consumer = nullptr;
};
struct Session {
    int generation = 0, writing = -1;
    uint64_t epoch = 0;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    SlotState state;
    std::array<Slot, 3> slots;
    struct Retired { int slot; EGLDisplay display; EGLContext context; bool destroyed = false; };
    std::vector<Retired> retired;
};
struct Lease {
    std::shared_ptr<Session> owner; int slot = -1;
    EGLDisplay display = EGL_NO_DISPLAY; EGLContext context = EGL_NO_CONTEXT;
};
inline std::mutex mutex;
inline EGLDisplay share_display = EGL_NO_DISPLAY;
inline EGLContext share_context = EGL_NO_CONTEXT;
inline uint64_t share_epoch = 0;
inline std::map<int, std::shared_ptr<Session>> sessions;
inline std::map<int, Lease> leases;
inline int next_token = 0;
inline void wait(GLsync& fence) {
    if (fence) { glWaitSync(fence, 0, GL_TIMEOUT_IGNORED); glDeleteSync(fence); fence = nullptr; }
}
// Must run with a context in the share group current. No leased slot can be
// destroyed; close detaches the producer before a consumer can retire it.
inline void destroy(Session& session) {
    for (auto& slot : session.slots) {
        wait(slot.producer); wait(slot.consumer);
        if (slot.texture) glDeleteTextures(1, &slot.texture);
        slot = {};
    }
    if (session.surface != EGL_NO_SURFACE) eglDestroySurface(session.display, session.surface);
    if (session.context != EGL_NO_CONTEXT) eglDestroyContext(session.display, session.context);
    session.context = EGL_NO_CONTEXT; session.surface = EGL_NO_SURFACE;
}
inline void error(JNIEnv* env, const char* text) {
    jclass type = env->FindClass("java/lang/IllegalStateException");
    if (type) { env->ThrowNew(type, text); env->DeleteLocalRef(type); }
}
}
// Configure on the presenter owner before opening a movie. Stop/await the
// decoder and return presenter leases before destroying the share context.
inline void set_share(EGLDisplay display, EGLContext context) {
    std::lock_guard lock(detail::mutex);
    if (display != detail::share_display || context != detail::share_context) ++detail::share_epoch;
    detail::share_display = display; detail::share_context = context;
}
inline void reset_share() { set_share(EGL_NO_DISPLAY, EGL_NO_CONTEXT); }
// The consumer's ES3 context must be current for both acquisition and release.
inline Frame acquire_latest(int generation = 0, int displayed_generation = 0, int displayed_sequence = 0) {
    std::lock_guard lock(detail::mutex);
    for (auto it = detail::sessions.rbegin(); it != detail::sessions.rend(); ++it) {
        auto session = it->second;
        if (generation && session->generation != generation) continue;
        if (session->epoch != detail::share_epoch || detail::share_context == EGL_NO_CONTEXT || !session->retired.empty()) continue;
        int index = session->state.acquire();
        if (index < 0) continue;
        auto& slot = session->slots[index];
        // Compare the native publication while holding the producer lock.
        // An already visible frame needs neither a token nor a new GPU
        // consumer fence. Preserve both fences for the next real use.
        if (session->generation == displayed_generation && slot.sequence == displayed_sequence) {
            session->state.release(index);
            return {};
        }
        if (detail::next_token == INT_MAX) { session->state.release(index); return {}; }
        detail::wait(slot.producer);
        int token = ++detail::next_token;
        detail::leases.emplace(token, detail::Lease{session, index, eglGetCurrentDisplay(), eglGetCurrentContext()});
        return {slot.texture, slot.width, slot.height, slot.sequence, session->generation, token};
    }
    return {};
}
inline bool release(int token) {
    std::lock_guard lock(detail::mutex);
    auto it = detail::leases.find(token);
    if (it == detail::leases.end()) return false;
    auto session = it->second.owner;
    if (eglGetCurrentDisplay() != it->second.display || eglGetCurrentContext() != it->second.context) return false;
    auto& slot = session->slots[it->second.slot];
    // Preserve the token and prior fence if the new fence cannot be made.
    // The caller can retire it without issuing any more GL commands.
    GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!fence) return false;
    glFlush();
    if (slot.consumer) glDeleteSync(slot.consumer);
    slot.consumer = fence;
    session->state.release(it->second.slot); detail::leases.erase(it);
    if (session->state.closed() && session->state.idle()) {
        detail::destroy(*session); detail::sessions.erase(session->generation);
    }
    return true;
}
// No GL/EGL calls. Remove a failed token, but quarantine its slot so neither
// the producer nor close can reuse/delete storage still read by the GPU.
inline bool retire(int token) {
    std::lock_guard lock(detail::mutex);
    auto it = detail::leases.find(token); if (it == detail::leases.end()) return false;
    const auto lease = it->second;
    lease.owner->retired.push_back({lease.slot, lease.display, lease.context});
    detail::leases.erase(it); return true;
}
// Call with the original consumer context current. Only failed tokens cause
// a finish; the normal frame path keeps asynchronous producer/consumer fences.
inline size_t collect_retired() {
    std::lock_guard lock(detail::mutex);
    const auto display = eglGetCurrentDisplay(); const auto context = eglGetCurrentContext();
    if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) return 0;
    bool finished = false; size_t count = 0;
    for (auto it = detail::sessions.begin(); it != detail::sessions.end();) {
        auto session = it->second;
        for (auto item = session->retired.begin(); item != session->retired.end();) {
            // A new consumer can have the same EGL handle. Only nativeClose
            // can release a destroyed consumer's still-quarantined slot.
            if (item->destroyed || item->display != display || item->context != context) { ++item; continue; }
            if (!finished) {
                glFinish();
                if (glGetError() != GL_NO_ERROR) return 0;
                finished = true;
            }
            session->state.release(item->slot); item = session->retired.erase(item); ++count;
        }
        if (session->state.closed() && session->state.idle()) {
            detail::destroy(*session); it = detail::sessions.erase(it);
        } else ++it;
    }
    return count;
}
// Last resort after the named consumer context has been destroyed. No GL calls
// or texture reuse occur here. A live decoder keeps the slot quarantined until
// its ordinary stop/await, so lifecycle events need not stop playback. EGL
// owns pending commands; destroying the final producer reference lets driver
// reclamation follow share-group lifetime without deleting live GPU storage.
// Try collect_retired() first to reclaim GL objects immediately when possible.
inline size_t retire_destroyed_context(EGLDisplay display, EGLContext context) {
    std::lock_guard lock(detail::mutex);
    size_t count = 0;
    for (auto it = detail::sessions.begin(); it != detail::sessions.end();) {
        auto session = it->second;
        for (auto item = session->retired.begin(); item != session->retired.end();) {
            if (item->display != display || item->context != context) { ++item; continue; }
            if (!item->destroyed) { item->destroyed = true; ++count; }
            if (session->state.closed()) {
                session->state.release(item->slot); item = session->retired.erase(item);
            } else ++item;
        }
        if (session->state.closed() && session->state.idle()) {
            if (session->surface != EGL_NO_SURFACE) eglDestroySurface(session->display, session->surface);
            if (session->context != EGL_NO_CONTEXT) eglDestroyContext(session->display, session->context);
            session->surface = EGL_NO_SURFACE; session->context = EGL_NO_CONTEXT;
            it = detail::sessions.erase(it);
        } else ++it;
    }
    return count;
}
}

extern "C" JNIEXPORT jboolean JNICALL
Java_org_majiro_player_VideoSharedTexture_nativeOpen(JNIEnv*, jclass, jint generation) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    if (generation <= 0 || detail::share_display == EGL_NO_DISPLAY || detail::share_context == EGL_NO_CONTEXT
        || detail::sessions.count(generation)) return JNI_FALSE;
    auto session = std::make_shared<detail::Session>(); session->generation = generation;
    session->epoch = detail::share_epoch;
    session->display = detail::share_display;
    const EGLint attributes[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE,
        EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr; EGLint count = 0;
    if (!eglChooseConfig(session->display, attributes, &config, 1, &count) || !count) return JNI_FALSE;
    const EGLint context[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    session->context = eglCreateContext(session->display, config, detail::share_context, context);
    if (session->context == EGL_NO_CONTEXT) return JNI_FALSE;
    const EGLint surface[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    session->surface = eglCreatePbufferSurface(session->display, config, surface);
    if (session->surface == EGL_NO_SURFACE || !eglMakeCurrent(session->display, session->surface, session->surface, session->context)) {
        if (session->surface != EGL_NO_SURFACE) eglDestroySurface(session->display, session->surface);
        eglDestroyContext(session->display, session->context); return JNI_FALSE;
    }
    detail::sessions.emplace(generation, session); return JNI_TRUE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_org_majiro_player_VideoSharedTexture_nativeValid(JNIEnv*, jclass, jint generation) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    auto found = detail::sessions.find(generation);
    return found != detail::sessions.end() && found->second->epoch == detail::share_epoch
        && found->second->retired.empty() && detail::share_context != EGL_NO_CONTEXT ? JNI_TRUE : JNI_FALSE;
}
// A recycled EGL handle is not a share-group identity. Read the epoch of
// the calling movie producer, never the epoch of an unrelated new owner.
extern "C" JNIEXPORT jlong JNICALL
Java_org_majiro_player_VideoSharedTexture_nativeShareEpoch(JNIEnv*, jclass, jint generation) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    const auto found = detail::sessions.find(generation);
    if (found == detail::sessions.end()) return 0;
    const auto& session = *found->second;
    if (session.state.closed() || !session.retired.empty() || session.epoch != detail::share_epoch ||
        detail::share_context == EGL_NO_CONTEXT || session.display != eglGetCurrentDisplay() ||
        session.context != eglGetCurrentContext()) return 0;
    return static_cast<jlong>(session.epoch);
}
extern "C" JNIEXPORT jint JNICALL
Java_org_majiro_player_VideoSharedTexture_nativeWritable(JNIEnv* env, jclass, jint generation, jint width, jint height) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    auto found = detail::sessions.find(generation);
    if (found == detail::sessions.end() || width <= 0 || height <= 0 || uint64_t(width)*height > 16u*1024*1024) {
        detail::error(env, "invalid shared movie dimensions or generation"); return 0;
    }
    auto& session = *found->second;
    if (session.writing >= 0) { detail::error(env, "shared movie writer already acquired"); return 0; }
    int index = session.state.writable(); if (index < 0) return 0;
    session.writing = index;
    auto& slot = session.slots[index]; detail::wait(slot.consumer); detail::wait(slot.producer);
    const bool create = !slot.texture;
    if (create) glGenTextures(1, &slot.texture);
    glBindTexture(GL_TEXTURE_2D, slot.texture);
    if (create) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (slot.width != width || slot.height != height) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        slot.width = width; slot.height = height;
    }
    if (!slot.texture || glGetError() != GL_NO_ERROR) { detail::error(env, "shared movie texture allocation failed"); return 0; }
    return jint(slot.texture);
}
extern "C" JNIEXPORT void JNICALL
Java_org_majiro_player_VideoSharedTexture_nativePublish(JNIEnv* env, jclass, jint generation, jint texture, jint sequence) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    auto found = detail::sessions.find(generation);
    if (found == detail::sessions.end()) { detail::error(env, "stale shared movie generation"); return; }
    auto& session = *found->second;
    if (session.writing < 0 || session.slots[session.writing].texture != GLuint(texture)) {
        detail::error(env, "shared movie writer texture mismatch"); return;
    }
    auto& slot = session.slots[session.writing];
    slot.producer = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); glFlush();
    if (!slot.producer) { detail::error(env, "shared movie publication fence failed"); return; }
    try { session.state.publish(session.writing, sequence); }
    catch (const std::exception& failure) { detail::error(env, failure.what()); return; }
    slot.sequence = sequence; session.writing = -1;
}
extern "C" JNIEXPORT void JNICALL
Java_org_majiro_player_VideoSharedTexture_nativeClose(JNIEnv*, jclass, jint generation) {
    using namespace majiro::android_host::video_shared;
    std::lock_guard lock(detail::mutex);
    auto found = detail::sessions.find(generation); if (found == detail::sessions.end()) return;
    auto session = found->second;
    session->state.close(); session->writing = -1;
    // Close only after Java has deleted its OES/FBO objects. Finish this
    // producer before detaching, keeping acquired texture leases alive.
    glFinish();
    // Destroyed consumers can issue no new reads. Stop forbids producer reuse;
    // GL deletion below may defer the physical storage until queued GPU reads
    // finish. Keep any still-live consumer quarantine for collect/retire later.
    for (auto item = session->retired.begin(); item != session->retired.end();) {
        if (item->destroyed) { session->state.release(item->slot); item = session->retired.erase(item); }
        else ++item;
    }
    if (session->state.idle()) {
        for (auto& slot : session->slots) {
            detail::wait(slot.producer); detail::wait(slot.consumer);
            if (slot.texture) glDeleteTextures(1, &slot.texture); slot = {};
        }
    }
    eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (session->state.idle()) { detail::destroy(*session); detail::sessions.erase(found); }
    eglReleaseThread();
}
