#pragma once
#include "movie_frame_copy.hpp"
// Include within game_host.cpp's existing anonymous namespace, after movie_asset
// and before host_functions. Uses its JNI/Lua/pixel helpers and movie_rgba.
// Explicit target-host PSP extension; no stock Majiro syscall behavior is assumed.
struct PspMovieLease { int generation,page; };
std::map<int,PspMovieLease> psp_movie_leases;
jclass psp_movie_class=nullptr;

jclass psp_movie_java() {
    if(psp_movie_class)return psp_movie_class;
    // SDL may call from a native-created thread. Use the app class loader,
    // rather than FindClass's native-thread system class loader.
    auto cls=env->FindClass("java/lang/Class");checked_java();
    auto loader=env->CallObjectMethod(bridge,env->GetMethodID(cls,"getClassLoader","()Ljava/lang/ClassLoader;"));
    env->DeleteLocalRef(cls);checked_java();
    auto loader_class=env->FindClass("java/lang/ClassLoader");checked_java();
    auto name=java_string("org.majiro.player.MovieTextures");
    auto local=static_cast<jclass>(env->CallObjectMethod(loader,
        env->GetMethodID(loader_class,"loadClass","(Ljava/lang/String;)Ljava/lang/Class;"),name));
    env->DeleteLocalRef(name);env->DeleteLocalRef(loader);env->DeleteLocalRef(loader_class);checked_java();
    psp_movie_class=static_cast<jclass>(env->NewGlobalRef(local));env->DeleteLocalRef(local);checked_java();
    need(psp_movie_class!=nullptr,"movie evidence class unavailable");return psp_movie_class;
}
jmethodID psp_movie_method(const char* name,const char* signature) {
    auto result=env->GetStaticMethodID(psp_movie_java(),name,signature);checked_java();
    need(result!=nullptr,"movie evidence JNI method unavailable");return result;
}
int psp_movie_integer(lua_State* state,int index,int minimum=0) {
    need(lua_type(state,index)==LUA_TNUMBER,"movie evidence integer required");
    const auto value=lua_tonumber(state,index);
    need(value>=minimum&&value<=2147483647.0,"movie evidence integer outside range");
    need(double(int(value))==value,"fractional movie evidence integer");return int(value);
}
int psp_movie(lua_State* state) {
    const auto action=argument(state,1);
    if(action=="generation") {
        int generation=env->CallStaticIntMethod(psp_movie_java(),psp_movie_method("generation","()I"));
        checked_java();lua_pushinteger(state,generation);return 1;
    }
    const int generation=psp_movie_integer(state,2,1);
    if(action=="receipt") {
        auto array=static_cast<jintArray>(env->CallStaticObjectMethod(psp_movie_java(),
            psp_movie_method("receipt","(I)[I"),jint(generation)));checked_java();
        need(array!=nullptr&&env->GetArrayLength(array)==10,"invalid actual movie receipt");
        jint values[10];env->GetIntArrayRegion(array,0,10,values);env->DeleteLocalRef(array);checked_java();
        need(values[0]==generation,"stale actual movie receipt");
        const char* names[]={"generation","ready","eof","stop_requested","released","failed",
                             "sequence","width","height","leases"};
        lua_newtable(state);
        for(int n=0;n<10;++n)number_field(state,names[n],values[n]);
        auto message=static_cast<jstring>(env->CallStaticObjectMethod(psp_movie_java(),
            psp_movie_method("receiptError","(I)Ljava/lang/String;"),jint(generation)));checked_java();
        auto error=native_string(message);env->DeleteLocalRef(message);text_field(state,"error",error);return 1;
    }
    if(action=="request_stop"||action=="forget") {
        env->CallStaticVoidMethod(psp_movie_java(),psp_movie_method(action=="forget"?"forgetReceipt":"requestStop","(I)V"),jint(generation));
        checked_java();lua_pushinteger(state,0);return 1;
    }
    if(action=="acquire") {
        const int after=psp_movie_integer(state,3),page=psp_movie_integer(state,4,1);
        const int token=env->CallStaticIntMethod(psp_movie_java(),psp_movie_method("acquireFrame","(II)I"),
            jint(generation),jint(after));checked_java();
        if(token==0){lua_pushinteger(state,0);return 1;}
        bool page_created=false;
        try {
            need(token>0&&!psp_movie_leases.count(token),"duplicate actual movie frame token");
            auto info=static_cast<jintArray>(env->CallStaticObjectMethod(psp_movie_java(),
                psp_movie_method("acquiredFrameInfo","(I)[I"),jint(token)));checked_java();
            need(info!=nullptr,"acquired movie frame metadata unavailable");
            if(env->GetArrayLength(info)!=4){env->DeleteLocalRef(info);throw std::runtime_error("movie lease frame header missing");}
            jint head[4];env->GetIntArrayRegion(info,0,4,head);env->DeleteLocalRef(info);checked_java();
            need(head[2]>after&&(head[3]==0||head[3]==1),"movie lease frame sequence or format");
            const size_t bytes=movie_rgba_byte_size(head[0],head[1]);
            majiro::Image snapshot;snapshot.width=unsigned(head[0]);snapshot.height=unsigned(head[1]);
            snapshot.rgba.resize(bytes);
            if(head[3]==1) {
                auto buffer=env->CallStaticObjectMethod(psp_movie_java(),
                    psp_movie_method("acquiredFrameRgba","(I)Ljava/nio/ByteBuffer;"),jint(token));checked_java();
                need(buffer!=nullptr,"acquired direct movie frame unavailable");
                try {
                    const auto capacity=env->GetDirectBufferCapacity(buffer);
                    const auto* data=static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer));checked_java();
                    need(capacity>=0,"acquired movie buffer is not direct");
                    movie_copy_bottom_up_rgba(snapshot.rgba.data(),snapshot.rgba.size(),data,size_t(capacity),head[0],head[1]);
                }catch(...){env->DeleteLocalRef(buffer);throw;}
                env->DeleteLocalRef(buffer);
            }else {
                // A saturated/oversized pool retains the existing immutable
                // heap snapshot path rather than overwriting any held lease.
                auto array=static_cast<jintArray>(env->CallStaticObjectMethod(psp_movie_java(),
                    psp_movie_method("acquiredFrameReadOnly","(I)[I"),jint(token)));checked_java();
                need(array!=nullptr,"acquired fallback movie frame unavailable");
                if(uint64_t(env->GetArrayLength(array))!=bytes/4+3){env->DeleteLocalRef(array);throw std::runtime_error("movie fallback frame bounds");}
                jint packed_head[3];env->GetIntArrayRegion(array,0,3,packed_head);checked_java();
                if(packed_head[0]!=head[0]||packed_head[1]!=head[1]||packed_head[2]!=head[2]) {
                    env->DeleteLocalRef(array);throw std::runtime_error("movie fallback frame metadata changed");
                }
                env->GetIntArrayRegion(array,3,jsize(bytes/4),reinterpret_cast<jint*>(snapshot.rgba.data()));
                env->DeleteLocalRef(array);checked_java();
            }
            // The synchronous frame command copies the immutable snapshot to
            // a distinct page. Restore the stock presentation buffer before
            // returning; later decoder refreshes cannot change this page.
            auto previous=std::move(movie_rgba);movie_rgba=std::move(snapshot);
            std::string response;
            try {response=majiro::pixels::command("load "+std::to_string(page)+" 1 movie://texture");}
            catch(...){movie_rgba=std::move(previous);throw;}
            movie_rgba=std::move(previous);need(response.rfind("OK",0)==0,response);page_created=true;
            psp_movie_leases.emplace(token,PspMovieLease{generation,page});
            lua_newtable(state);number_field(state,"token",token);number_field(state,"generation",generation);
            number_field(state,"sequence",head[2]);number_field(state,"page",page);
            number_field(state,"width",head[0]);number_field(state,"height",head[1]);return 1;
        }catch(...) {
            if(page_created)majiro::pixels::command("release "+std::to_string(page));
            env->CallStaticVoidMethod(psp_movie_java(),psp_movie_method("releaseFrame","(II)V"),jint(generation),jint(token));
            checked_java();throw;
        }
    }
    if(action=="release") {
        const int token=psp_movie_integer(state,3,1);
        auto lease=psp_movie_leases.find(token);
        need(lease!=psp_movie_leases.end()&&lease->second.generation==generation,"stale actual movie lease release");
        const auto response=majiro::pixels::command("release "+std::to_string(lease->second.page));
        need(response.rfind("OK",0)==0,response);
        env->CallStaticVoidMethod(psp_movie_java(),psp_movie_method("releaseFrame","(II)V"),jint(generation),jint(token));
        checked_java();psp_movie_leases.erase(lease);lua_pushinteger(state,0);return 1;
    }
    throw std::runtime_error("unknown PSP movie evidence operation: "+action);
}
void psp_movie_clear() {
    for(auto lease:psp_movie_leases) {
        auto response=majiro::pixels::command("release "+std::to_string(lease.second.page));
        need(response.rfind("OK",0)==0,response);
        env->CallStaticVoidMethod(psp_movie_java(),psp_movie_method("releaseFrame","(II)V"),
            jint(lease.second.generation),jint(lease.first));checked_java();
    }
    psp_movie_leases.clear();
    if(psp_movie_class){env->DeleteGlobalRef(psp_movie_class);psp_movie_class=nullptr;}
}
