"""Exercise production movie GPU/CPU paths and shared-slot ownership offline."""
from pathlib import Path
import json
import subprocess
import sys

sys.path[:0] = [str(Path(__file__).resolve().parents[1] / "convert"),
                str(Path(__file__).resolve().parents[1] / "build")]
from port_common import ROOT, read_json, sha256, timestamp, write_json
from build_player_core import msvc_environment


def method(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


JAVA = r"""package org.majiro.player;
import java.io.*;import java.nio.*;import java.util.concurrent.CountDownLatch;
public final class VideoSharedChecks {
 static int checks;
 static void check(boolean value,String name){++checks;if(!value)throw new AssertionError(name);}
 static void rejects(Runnable action){try{action.run();throw new AssertionError("accepted invalid state");}
   catch(IllegalArgumentException|IllegalStateException expected){++checks;}}
 static final class Backend implements VideoSharedTexture.Backend {
  boolean supported=true,valid=true;int opened,closed,writes,publishes;
  public boolean open(int generation){++opened;return supported;}
  public boolean valid(int generation){return valid;}
  public int writable(int generation,int width,int height){return ++writes;}
  public void publish(int generation,int texture,int sequence){++publishes;}
  public void close(int generation){++closed;}
 }
 static final class Texture {void updateTexImage(){}void getTransformMatrix(float[] value){value[0]=1;}}
 static final class Player {int getVideoWidth(){return 1280;}int getVideoHeight(){return 720;}}
 static final class GLES11Ext {static final int GL_TEXTURE_EXTERNAL_OES=0x8d65;}
 static final class EGL14 {static boolean available=true;static boolean eglMakeCurrent(Object a,Object b,Object c,Object d){return available;}}
 static final class GLES20 {
  static final int GL_FRAMEBUFFER=1,GL_COLOR_ATTACHMENT0=2,GL_TEXTURE_2D=3,
   GL_FRAMEBUFFER_COMPLETE=4,GL_TEXTURE_MIN_FILTER=5,GL_TEXTURE_MAG_FILTER=6,
   GL_NEAREST=7,GL_RGBA=8,GL_UNSIGNED_BYTE=9,GL_TEXTURE0=10,GL_FLOAT=11,GL_TRIANGLE_STRIP=12,GL_NO_ERROR=0;
  static long readBytes;static int reads,draws;
  static void glBindFramebuffer(int a,int b){}static void glFramebufferTexture2D(int a,int b,int c,int d,int e){}
  static int glCheckFramebufferStatus(int a){return GL_FRAMEBUFFER_COMPLETE;}
  static void glGenTextures(int n,int[] names,int offset){names[offset]=77;}
  static void glBindTexture(int a,int b){}static void glTexImage2D(int a,int b,int c,int w,int h,int d,int e,int f,Buffer g){}
  static void glTexParameteri(int a,int b,int c){}static void glViewport(int a,int b,int c,int d){}
  static void glUseProgram(int a){}static void glActiveTexture(int a){}
  static void glVertexAttribPointer(int a,int b,int c,boolean d,int e,Buffer f){}
  static void glEnableVertexAttribArray(int a){}static void glUniformMatrix4fv(int a,int b,boolean c,float[] d,int e){}
  static void glUniform1i(int a,int b){}static void glDrawArrays(int a,int b,int c){++draws;}
  static void glReadPixels(int a,int b,int w,int h,int c,int d,Buffer out){
   ++reads;readBytes+=(long)w*h*4;ByteBuffer bytes=(ByteBuffer)out;
   bytes.put(0,(byte)0x12);bytes.put(bytes.limit()-1,(byte)0x34);
  }
  static int glGetError(){return GL_NO_ERROR;}
  static void reset(){reads=draws=0;readBytes=0;}
 }
 static class Base {
  int width=1280,height=720,sequence,framebuffer=9,cpuTexture,cpuWidth,cpuHeight;
  int program,textureId,positionAttribute,textureAttribute,transformUniform,samplerUniform;
  boolean closed,sharedMode=true,sharedContextOwned=true;
  Object display,pbuffer,glContext;
  MovieFrame pixels;ByteBuffer rgba;
  final MovieFramePool framePool=new MovieFramePool(3,32L*1024*1024);
  final MovieReceipts receipts=new MovieReceipts();final MovieReceipts.Receipt receipt=receipts.begin();
  final CountDownLatch firstFrame=new CountDownLatch(1);final float[] transform=new float[16];
  final FloatBuffer quad=ByteBuffer.allocateDirect(64).order(ByteOrder.nativeOrder()).asFloatBuffer();
  final Texture texture=new Texture();final Player player=new Player();final Backend backend=new Backend();
  final VideoSharedTexture shared=new VideoSharedTexture(receipt.generation,backend);
  Base(){shared.open();}
  void resize(int w,int h){width=w;height=h;}
  void close(){if(pixels!=null){pixels.release();pixels=null;}receipts.released(receipt);framePool.close();shared.close();}
 }
 static final class Before extends Base {
 // BEFORE
 }
 static final class After extends Base {
 // AFTER
 }
 public static void main(String[] args)throws Exception {
  Backend backend=new Backend();VideoSharedTexture producer=new VideoSharedTexture(7,backend);
  check(producer.open()&&producer.valid(),"shared open");rejects(()->producer.open());
  int texture=producer.writable(1280,720);rejects(()->producer.writable(1,1));
  rejects(()->producer.publish(texture+1,1));producer.publish(texture,1);
  int second=producer.writable(2,2);rejects(()->producer.publish(second,1));producer.publish(second,2);
  backend.valid=false;check(!producer.valid(),"context generation invalidated");
  producer.close();producer.close();check(backend.closed==1,"idempotent owner close");
  rejects(()->producer.writable(1,1));rejects(()->producer.publish(second,3));
  Backend unsupported=new Backend();unsupported.supported=false;
  VideoSharedTexture fallback=new VideoSharedTexture(8,unsupported);
  check(!fallback.open(),"unsupported context fallback");fallback.close();check(unsupported.closed==0,"no unowned native close");
  Before before=new Before();GLES20.reset();
  for(int n=0;n<541;++n)before.captureFrame();
  long beforeBytes=GLES20.readBytes;int beforeReads=GLES20.reads;
  check(before.sequence==541&&beforeReads==541,"baseline capture sequence");before.close();
  After after=new After();GLES20.reset();
  for(int n=0;n<541;++n)after.captureFrame();
  check(after.sequence==541&&after.backend.publishes==541,"shared capture sequence");
  check(GLES20.reads==0&&GLES20.readBytes==0,"zero CPU readback during supported playback");
  check(after.framePool.allocations()==0&&after.pixels==null,"no CPU frame storage during shared playback");
  int[] status=after.receipts.status(after.receipt.generation);
  check(status[6]==541&&status[7]==1280&&status[8]==720,"real frame metadata");
  check(after.receipts.acquire(after.receipt.generation,0)==0,"metadata is not a fabricated pixel lease");
  after.materializeFrame();
  check(GLES20.reads==1&&after.sequence==541,"on demand CPU materialization retains sequence");
  int token=after.receipts.acquire(after.receipt.generation,540);
  check(token>0,"CPU lease after explicit read");
  check(after.receipts.frameInfo(token)[2]==541,"leased sequence");
  after.captureFrame();check(after.sequence==542,"capture after CPU sampling");
  check(after.receipts.frameInfo(token)[2]==541,"old leased frame immutable across publication");
  MovieFrame stale=MovieFrame.packedOwned(new int[]{1,1,1,0});
  rejects(()->after.receipts.materializeRetained(after.receipt,stale));stale.release();
  after.backend.valid=false;after.captureFrame();
  check(!after.sharedMode&&GLES20.reads==2&&after.sequence==543,"lost share context uses CPU fallback");
  EGL14.available=false;
  try{after.captureFrame();throw new AssertionError("lost EGL context accepted");}
  catch(IOException expected){++checks;}
  check(after.sequence==543,"lost EGL context does not fabricate a frame");EGL14.available=true;
  after.close();check(after.receipts.frameInfo(token)[2]==541,"lease survives decoder close");
  rejects(()->after.receipts.release(after.receipt.generation+1,token));
  rejects(()->after.receipts.forget(after.receipt.generation));
  after.receipts.release(after.receipt.generation,token);after.receipts.forget(after.receipt.generation);
  System.out.println("CHECKS "+checks);
  System.out.println("BASELINE_READS "+beforeReads);System.out.println("BASELINE_READ_BYTES "+beforeBytes);
  System.out.println("SHARED_PLAYBACK_READS 0");System.out.println("SHARED_PLAYBACK_READ_BYTES 0");
  System.out.println("ON_DEMAND_READ_BYTES "+(1280L*720*4));
 }
}
"""


CPP = r"""#include "video_slot_state.hpp"
#include <cassert>
#include <iostream>
#include <mutex>
#include <thread>
using majiro::android_host::video_shared::SlotState;
int main(){
 int checks=0;auto check=[&](bool v){++checks;assert(v);};SlotState slots;
 check(slots.acquire()==-1);int a=slots.writable();slots.publish(a,1);check(slots.acquire()==a);
 int b=slots.writable();slots.publish(b,2);check(slots.acquire()==b);
 int c=slots.writable();slots.publish(c,3);check(slots.acquire()==c);
 check(slots.writable()==-1);slots.release(a);int reuse=slots.writable();check(reuse==a);slots.publish(reuse,4);
 try{slots.publish(reuse,4);assert(false);}catch(const std::logic_error&){++checks;}
 slots.release(b);slots.release(c);slots.close();check(!slots.idle()||slots.closed());
 check(slots.acquire()==-1&&slots.writable()==-1);check(slots.idle());
 try{slots.release(a);assert(false);}catch(const std::logic_error&){++checks;}
 // Production locking surrounds this same state. Hold each consumer lease
 // until a following publication, including 20,000 producer/consumer turns.
 SlotState concurrent;std::mutex mutex;int published=0,consumed=0;bool done=false;
 std::thread producer([&]{for(int n=1;n<=20000;){std::lock_guard lock(mutex);
   int writable=concurrent.writable();if(writable<0)continue;concurrent.publish(writable,n);published=n++;}
   std::lock_guard lock(mutex);done=true;});
 std::thread consumer([&]{for(;;){std::lock_guard lock(mutex);int current=concurrent.acquire();
   if(current>=0){concurrent.release(current);++consumed;}if(done)break;}});
 producer.join();consumer.join();check(published==20000&&consumed>0);
 concurrent.close();check(concurrent.idle());
 SlotState replacement;check(replacement.acquire()==-1);int first=replacement.writable();replacement.publish(first,1);
 check(replacement.acquire()==first);replacement.close();check(!replacement.idle());replacement.release(first);check(replacement.idle());
 std::cout<<"CHECKS "<<checks<<" PUBLICATIONS "<<published<<"\n";
}
"""

GL_STUB = r"""#pragma once
#include <cassert>
#include <cstdint>
using EGLDisplay=void*;using EGLContext=void*;using EGLSurface=void*;using EGLConfig=void*;using EGLint=int;
#define EGL_NO_DISPLAY nullptr
#define EGL_NO_CONTEXT nullptr
#define EGL_NO_SURFACE nullptr
enum{EGL_RENDERABLE_TYPE=1,EGL_OPENGL_ES3_BIT_KHR,EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RED_SIZE,
 EGL_GREEN_SIZE,EGL_BLUE_SIZE,EGL_ALPHA_SIZE,EGL_NONE,EGL_CONTEXT_CLIENT_VERSION,EGL_WIDTH,EGL_HEIGHT};
using GLuint=unsigned;using GLsync=void*;
enum{GL_SYNC_GPU_COMMANDS_COMPLETE=1,GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_TEXTURE_MAG_FILTER,
 GL_LINEAR,GL_TEXTURE_WRAP_S,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE,GL_RGBA,GL_UNSIGNED_BYTE,GL_NO_ERROR=0};
constexpr uint64_t GL_TIMEOUT_IGNORED=~uint64_t(0);
inline bool current=false,canOpen=true,fenceAvailable=true;inline int allocated=0,deleted=0,fences=0,waits=0,finishes=0,destroyed=0,glError=0;
inline EGLDisplay currentDisplay=(void*)1;inline EGLContext currentContext=(void*)4;
inline EGLDisplay eglGetCurrentDisplay(){return current?currentDisplay:EGL_NO_DISPLAY;}
inline EGLContext eglGetCurrentContext(){return current?currentContext:EGL_NO_CONTEXT;}
inline int eglChooseConfig(EGLDisplay,const EGLint*,EGLConfig* config,int,EGLint* count){*config=(void*)3;*count=canOpen?1:0;return canOpen;}
inline EGLContext eglCreateContext(EGLDisplay,EGLConfig,EGLContext,const EGLint*){return (void*)4;}
inline EGLSurface eglCreatePbufferSurface(EGLDisplay,EGLConfig,const EGLint*){return (void*)5;}
inline int eglMakeCurrent(EGLDisplay display,EGLSurface,EGLSurface,EGLContext context){current=context!=nullptr;currentDisplay=display;currentContext=context;return 1;}
inline int eglDestroySurface(EGLDisplay,EGLSurface){return 1;}
inline int eglDestroyContext(EGLDisplay,EGLContext){++destroyed;return 1;}
inline int eglReleaseThread(){return 1;}
inline void glWaitSync(GLsync,int,uint64_t){assert(current);++waits;}
inline void glDeleteSync(GLsync){assert(current);}
inline GLsync glFenceSync(int,int){assert(current);return fenceAvailable?reinterpret_cast<void*>(uintptr_t(++fences)):nullptr;}
inline int flushes=0,sampler_parameters=0;
inline void glFlush(){assert(current);++flushes;}
inline void glFinish(){assert(current);++finishes;}
inline void glDeleteTextures(int count,const GLuint*){assert(current);deleted+=count;}
inline void glGenTextures(int count,GLuint* names){assert(current);for(int i=0;i<count;++i)names[i]=++allocated;}
inline void glBindTexture(int,GLuint){assert(current);}
inline void glTexParameteri(int,int,int){assert(current);++sampler_parameters;}
inline void glTexImage2D(int,int,int,int,int,int,int,int,const void*){assert(current);}
inline int glGetError(){int error=glError;glError=0;return error;}
"""

REGISTRY = r"""#include "video_shared_texture.hpp"
#include <iostream>
using namespace majiro::android_host::video_shared;
int main(){
 int checks=0;auto check=[&](bool v){++checks;assert(v);};
 check(!Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,1));
 set_share((void*)1,(void*)2);canOpen=false;
 check(!Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,1));canOpen=true;
 check(Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,1));
 check(!Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,1));
 check(Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,1));
 const auto epoch=[](int generation){return Java_org_majiro_player_VideoSharedTexture_nativeShareEpoch(nullptr,nullptr,generation);};
 const auto first_epoch=epoch(1);
 check(first_epoch!=0&&epoch(2)==0);
 currentContext=(void*)99;check(epoch(1)==0);currentContext=(void*)4;
 check(epoch(1)==first_epoch);
 check(!acquire_latest());
 int first=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,1280,720);
 Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,1,first,1);
 auto a=acquire_latest(1);check(a&&a.sequence==1&&a.width==1280&&waits==1);
 const int token_before=detail::next_token,waits_before=waits,fences_before=fences,flushes_before=flushes;
 for(int i=0;i<128;++i)check(!acquire_latest(1,1,1));
 check(detail::next_token==token_before&&detail::leases.size()==1&&waits==waits_before);
 check(fences==fences_before&&flushes==flushes_before);
 // A new movie can reuse the sequence. An invalidated output must also
 // accept the same frame even if no newer decode has completed.
 auto different_movie=acquire_latest(1,2,1);check(different_movie&&release(different_movie.token));
 auto redraw=acquire_latest(1,0,1);check(redraw&&release(redraw.token));
 int second=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,640,360);
 check(second!=first);Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,1,second,2);
 auto b=acquire_latest(1,1,1);check(b&&b.sequence==2&&b.width==640);
 int third=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,640,360);
 Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,1,third,3);
 auto c=acquire_latest(1);check(c&&c.sequence==3);
 check(Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,640,360)==0);
 check(release(a.token)&&!release(a.token));
 check(sampler_parameters==12);
 const int prior_waits=waits;
 int reused=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,640,360);
 check(sampler_parameters==12&&waits==prior_waits+1);
 check(reused==first&&waits>=4);Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,1,reused,4);
 reset_share();check(!Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,1)&&!acquire_latest());
 set_share((void*)1,(void*)2);
 check(epoch(1)==0&&!Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,1));
 reset_share();
 Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,1);
 check(finishes==1&&deleted==0&&destroyed==0&&!current);
 current=true;currentDisplay=(void*)1;currentContext=(void*)4;
 check(release(b.token)&&deleted==0);check(release(c.token)&&deleted==3&&destroyed==1);
 Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,1);
 set_share((void*)1,(void*)9);check(Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,2));
 check(!acquire_latest(1));Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,2);
 check(destroyed==2&&!current);reset_share();
 // A failed fence keeps the lease live until an explicit no-GL retirement.
 set_share((void*)1,(void*)9);check(Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,3));
 int failed=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,3,8,8);
 Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,3,failed,1);
 auto retired=acquire_latest(3);check(bool(retired));fenceAvailable=false;
 check(!release(retired.token)&&detail::leases.count(retired.token)==1);fenceAvailable=true;
 int oldFences=fences,oldDeleted=deleted;current=false;
 check(retire(retired.token)&&!retire(retired.token)&&detail::leases.empty());
 check(fences==oldFences&&deleted==oldDeleted&&!Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,3));
 check(!acquire_latest(3)&&collect_retired()==0);
 current=true;currentContext=(void*)4;currentDisplay=(void*)1;
 glError=0x507;check(collect_retired()==0&&!detail::sessions.at(3)->retired.empty());
 int oldFinishes=finishes;check(collect_retired()==1&&finishes==oldFinishes+1);
 check(collect_retired()==0&&finishes==oldFinishes+1);
 Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,3);check(detail::sessions.empty());
 // When a consumer cannot be restored, close the producer first and retire
 // only after that exact consumer context has been destroyed. No GL needed.
 check(Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,4));
 failed=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,4,8,8);
 Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,4,failed,1);
 auto abandoned=acquire_latest(4);check(retire(abandoned.token));
 check(retire_destroyed_context((void*)1,(void*)99)==0&&detail::sessions.count(4)==1);
 check(retire_destroyed_context((void*)1,(void*)4)==1&&detail::sessions.count(4)==1);
 // The stub reuses the same EGL handles. A new share epoch must not
 // revive an old generation or collect its destroyed consumer's lease.
 const auto prior_epoch=detail::share_epoch;
 reset_share();set_share((void*)1,(void*)9);
 check(detail::share_epoch>prior_epoch&&!acquire_latest(4)&&epoch(4)==0);
 const auto before_collect=finishes;
 check(collect_retired()==0&&finishes==before_collect);
 check(!detail::sessions.at(4)->state.idle()&&!Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,4));
 Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,4);check(detail::sessions.empty());
 check(Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,5));
 check(Java_org_majiro_player_VideoSharedTexture_nativeValid(nullptr,nullptr,5));
 check(epoch(5)!=0&&epoch(5)!=first_epoch&&epoch(4)==0);
 failed=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,5,8,8);
 Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,5,failed,1);
 abandoned=acquire_latest(5);check(retire(abandoned.token));
 Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,5);oldDeleted=deleted;int oldDestroyed=destroyed;
 check(retire_destroyed_context((void*)1,(void*)99)==0&&detail::sessions.count(5)==1);
 check(retire_destroyed_context((void*)1,(void*)4)==1&&detail::sessions.empty());
 check(deleted==oldDeleted&&destroyed==oldDestroyed+1&&!current);
 std::cout<<"CHECKS "<<checks<<"\n";
}
"""

ANGLE_TEST = r"""#include <windows.h>
#include "video_shared_texture.hpp"
#include <iostream>
#include <thread>
#include <future>
#include <string>
using namespace majiro::android_host::video_shared;
int main(int argc,char** argv){
 if(argc!=2)return 2;SetDllDirectoryA(argv[1]);auto egl=LoadLibraryA("libEGL.dll"),gles=LoadLibraryA("libGLESv2.dll");
 if(!egl||!gles)throw std::runtime_error("ANGLE load failed");
 // LOAD
 EGLDisplay display=eglGetDisplay(EGL_DEFAULT_DISPLAY);EGLint major=0,minor=0;
 if(display==EGL_NO_DISPLAY||!eglInitialize(display,&major,&minor))throw std::runtime_error("ANGLE initialize failed");
 const EGLint attributes[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT_KHR,EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,
  EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
 EGLConfig config=nullptr;EGLint count=0;if(!eglChooseConfig(display,attributes,&config,1,&count)||!count)
  throw std::runtime_error("ANGLE ES3 config failed");
 const EGLint contextAttributes[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
 EGLContext consumer=eglCreateContext(display,config,EGL_NO_CONTEXT,contextAttributes);
 const EGLint pbufferAttributes[]={EGL_WIDTH,8,EGL_HEIGHT,8,EGL_NONE};
 EGLSurface surface=eglCreatePbufferSurface(display,config,pbufferAttributes);
 if(!eglMakeCurrent(display,surface,surface,consumer))throw std::runtime_error("ANGLE consumer current failed");
 std::cout<<"RENDERER "<<glGetString(GL_RENDERER)<<"\n";set_share(display,consumer);
 int checks=0;auto check=[&](bool v){++checks;if(!v)throw std::runtime_error("ANGLE video check "+std::to_string(checks));};
 std::promise<void> produced,finish;auto finishFuture=finish.get_future();
 std::exception_ptr producerError;
 std::thread producer([&]{try{
  if(!Java_org_majiro_player_VideoSharedTexture_nativeOpen(nullptr,nullptr,1))throw std::runtime_error("ANGLE shared movie open");
  GLuint framebuffer=0;glGenFramebuffers(1,&framebuffer);
  for(int n=1;n<=3;++n){
   int texture=Java_org_majiro_player_VideoSharedTexture_nativeWritable(nullptr,nullptr,1,8,8);
   glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
   if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)throw std::runtime_error("ANGLE producer FBO");
   glViewport(0,0,8,8);glClearColor(n/4.f,0.5f,0.25f,1);glClear(GL_COLOR_BUFFER_BIT);
   if(glGetError()!=GL_NO_ERROR)throw std::runtime_error("ANGLE producer GL error");
   Java_org_majiro_player_VideoSharedTexture_nativePublish(nullptr,nullptr,1,texture,n);
  }
  produced.set_value();finishFuture.get();glDeleteFramebuffers(1,&framebuffer);
  Java_org_majiro_player_VideoSharedTexture_nativeClose(nullptr,nullptr,1);
 }catch(...){producerError=std::current_exception();try{produced.set_value();}catch(...){}}});
 produced.get_future().wait();if(producerError){finish.set_value();producer.join();std::rethrow_exception(producerError);}
 Frame a=acquire_latest(1),b=acquire_latest(1);check(bool(a)&&bool(b)&&a.sequence==3&&a.texture==b.texture);
 check(!acquire_latest(1,a.generation,a.sequence)&&detail::leases.size()==2);
 GLuint framebuffer=0;glGenFramebuffers(1,&framebuffer);glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);
 glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,a.texture,0);
 check(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
 unsigned char rgba[8*8*4]={};glReadPixels(0,0,8,8,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
 check(glGetError()==GL_NO_ERROR);check(rgba[0]>=190&&rgba[0]<=192&&rgba[1]>=127&&rgba[1]<=129&&rgba[2]>=63&&rgba[2]<=65&&rgba[3]==255);
 check(release(a.token));finish.set_value();producer.join();if(producerError)std::rethrow_exception(producerError);
 check(!acquire_latest(1));check(detail::sessions.count(1)==1);
 check(retire(b.token));check(detail::leases.empty()&&detail::sessions.count(1)==1);
 check(collect_retired()==1);check(collect_retired()==0);
 check(detail::sessions.empty()&&detail::leases.empty());
 glDeleteFramebuffers(1,&framebuffer);reset_share();check(glGetError()==GL_NO_ERROR);
 eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroySurface(display,surface);eglDestroyContext(display,consumer);eglTerminate(display);
 std::cout<<"CHECKS "<<checks<<"\n";
}
"""


def main():
    folder = ROOT / "archive/2026-12/20261203_performance_p0" / (timestamp().replace(":", "").replace("+", "_") + "_video_shared")
    folder.mkdir(parents=True, exist_ok=False)
    tools = read_json(ROOT / "reports/android_toolchain.json")
    java = Path(tools["java"]) / "bin"
    source = ROOT / "player/android/src/org/majiro/player"
    baseline = ROOT / "archive/2026-12/20261203_performance_p0/before_video_shared/MovieTextures.java"
    current = (source / "MovieTextures.java").read_text("utf8")
    before = method(baseline.read_text("utf8"), "void captureFrame()")
    after = "\n".join(method(current, signature) for signature in (
        "void captureFrame()", "void bindOutput(", "void bindCpuOutput()", "void materializeFrame()",
        "void drawCurrentFrame()", "void readPixels("))
    fixture = folder / "VideoSharedChecks.java"
    fixture.write_text(JAVA.replace("// BEFORE", before).replace("// AFTER", after), encoding="utf8")
    classes = folder / "classes"
    classes.mkdir()
    native_source = folder / "slot_checks.cpp"
    native_source.write_text(CPP, encoding="ascii")
    env = msvc_environment()
    compiler = Path(env["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64/cl.exe"

    def run(name, argv, env=None):
        result = subprocess.run(argv, capture_output=True, timeout=120, cwd=folder, env=env)
        (folder / (name + ".log")).write_bytes(result.stdout + result.stderr)
        assert result.returncode == 0, (name, result.stdout.decode("utf8", "replace"), result.stderr.decode("utf8", "replace"))
        return result.stdout.decode("utf8", "replace")

    try:
        run("java_compile", [str(java / "javac.exe"), "-encoding", "UTF-8", "-d", str(classes), str(fixture),
                             *(str(source / name) for name in ("VideoSharedTexture.java", "MovieReceipts.java", "MovieFrame.java", "MovieFramePool.java", "MovieFramePixels.java"))])
        java_output = run("production_paths", [str(java / "java.exe"), "-Xmx192m", "-cp", str(classes), "org.majiro.player.VideoSharedChecks"])
        exe = folder / "slot_checks.exe"
        run("native_compile", [str(compiler), "/nologo", "/std:c++20", "/EHsc", "/O2", "/I" + str(ROOT / "player/android"), str(native_source), "/Fe:" + str(exe), "/Fo:" + str(folder / "slot_checks.obj")], env)
        native_output = run("native_slots", [str(exe)], env)
        stubs = folder / "stubs"
        for name in ("EGL/egl.h", "EGL/eglext.h", "GLES3/gl3.h"):
            path = stubs / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "gl_stub.hpp"\n', encoding="ascii")
        (stubs / "gl_stub.hpp").write_text(GL_STUB, encoding="ascii")
        registry_source = folder / "registry_checks.cpp"
        registry_source.write_text(REGISTRY, encoding="ascii")
        registry_exe = folder / "registry_checks.exe"
        run("registry_compile", [str(compiler), "/nologo", "/std:c++20", "/EHsc", "/O2",
             "/I" + str(stubs), "/I" + str(ROOT / "player/android"), "/I" + str(java.parent / "include"),
             "/I" + str(java.parent / "include/win32"), str(registry_source), "/Fe:" + str(registry_exe),
             "/Fo:" + str(folder / "registry_checks.obj")], env)
        registry_output = run("registry_lifecycle", [str(registry_exe)], env)
        angle_root = Path(r"C:\Users\jingyue\AppData\Local\360ChromeX\Chrome\Application\22.3.3065.64")
        angle_report = {"executed": False, "reason": "Existing ANGLE runtime unavailable"}
        if (angle_root / "libEGL.dll").is_file() and (angle_root / "libGLESv2.dll").is_file():
            angle_stubs = folder / "angle_stubs"
            for name, text in {
                "EGL/egl.h": '#include <SDL3/SDL_egl.h>\n', "EGL/eglext.h": '#include <SDL3/SDL_egl.h>\n',
                "GLES3/gl3.h": '#include <SDL3/SDL_opengles2.h>\n#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117\n#define GL_TIMEOUT_IGNORED (~uint64_t(0))\n'
            }.items():
                path = angle_stubs / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="ascii")
            egl_names = "eglChooseConfig eglCreateContext eglCreatePbufferSurface eglMakeCurrent eglDestroySurface eglDestroyContext eglReleaseThread eglGetDisplay eglInitialize eglTerminate eglGetCurrentDisplay eglGetCurrentContext".split()
            gl_names = "glWaitSync glDeleteSync glFenceSync glFlush glFinish glDeleteTextures glGenTextures glBindTexture glTexParameteri glTexImage2D glGetError glGetString glGenFramebuffers glBindFramebuffer glFramebufferTexture2D glCheckFramebufferStatus glViewport glClearColor glClear glReadPixels glDeleteFramebuffers".split()
            signatures = {"glWaitSync": "void (GL_APIENTRY *)(GLsync,unsigned,uint64_t)",
                          "glDeleteSync": "void (GL_APIENTRY *)(GLsync)",
                          "glFenceSync": "GLsync (GL_APIENTRY *)(unsigned,unsigned)"}
            declarations = ['#include <windows.h>', '#include <cstdint>', '#include <SDL3/SDL_egl.h>', '#include <SDL3/SDL_opengles2.h>']
            for name in egl_names + gl_names:
                kind = signatures.get(name, "decltype(&" + name + ")")
                declarations.append("inline " + ("using Fn_" + name + "=" + kind + "; Fn_" + name if name in signatures else kind) + " p_" + name + "=nullptr;")
                declarations.append("#define " + name + " p_" + name)
            declarations = [line.replace("inline using", "using") for line in declarations]
            loader = "\n".join('p_' + name + '=reinterpret_cast<decltype(p_' + name + ')>(GetProcAddress(' + ('egl' if name.startswith('egl') else 'gles') + ',"' + name + '"));if(!p_' + name + ')throw std::runtime_error("missing ' + name + '");' for name in egl_names + gl_names)
            angle_source = folder / "angle_video_checks.cpp"
            angle_source.write_text("\n".join(declarations) + "\n" + ANGLE_TEST.replace("// LOAD", loader), encoding="ascii")
            angle_exe = folder / "angle_video_checks.exe"
            run("angle_compile", [str(compiler), "/nologo", "/std:c++20", "/EHsc", "/O2",
                 "/I" + str(angle_stubs), "/I" + str(ROOT / "references/player/SDL3/include"), "/I" + str(ROOT / "player/android"),
                 "/I" + str(java.parent / "include"), "/I" + str(java.parent / "include/win32"), str(angle_source),
                 "/Fe:" + str(angle_exe), "/Fo:" + str(folder / "angle_video_checks.obj")], env)
            angle_output = run("angle_real_contexts", [str(angle_exe), str(angle_root)], env)
            angle_report = {"executed": True, "checks": int(next(line[7:] for line in angle_output.splitlines() if line.startswith("CHECKS "))),
                            "renderer": next(line[9:] for line in angle_output.splitlines() if line.startswith("RENDERER ")),
                            "scope": "Production native registry on real separate ANGLE ES3 producer/consumer contexts and threads, fenced FBO pixel read, leased close and retired-lease glFinish collection."}
        ndk = Path(tools["sdk"]) / "ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
        header_check = folder / "header_check.cpp"
        header_check.write_text('#include "video_shared_texture.hpp"\n', encoding="ascii")
        run("android_native_compile", [str(ndk), "--target=aarch64-linux-android26", "-std=c++20", "-O2", "-fPIC", "-I" + str(ROOT / "player/android"), "-c", str(header_check), "-o", str(folder / "header_check.o")])
        # Compile production Java against the real Android/SDL/IJK APIs too.
        android_sources = [*source.glob("*.java"), *(ROOT / "references/player/ijk/java").rglob("*.java")]
        run("android_java_compile", [str(java / "javac.exe"), "-encoding", "UTF-8", "-source", "8", "-target", "8", "-bootclasspath",
             str(Path(tools["sdk"]) / "platforms/android-36/android.jar") + ";" + str(Path(tools["sdk"]) / "build-tools/36.0.0/core-lambda-stubs.jar"),
             "-classpath", str(ROOT / "references/player/SDL3/classes.jar"), "-d", str(classes), *map(str, android_sources)])
        values = {row.split()[0]: int(row.split()[1]) for row in java_output.splitlines()}
        report = {
            "status": "passed", "timestamp": timestamp(), "java_contract_checks": values["CHECKS"],
            "native_slot_checks": int(native_output.split()[1]), "concurrent_publications": 20000,
            "native_registry_lifecycle_checks": int(registry_output.split()[1]),
            "angle_shared_context_test": angle_report,
            "production_capture_trace": {"frames": 541, "width": 1280, "height": 720,
                "before_readbacks": values["BASELINE_READS"], "after_readbacks": values["SHARED_PLAYBACK_READS"],
                "before_cpu_readback_bytes": values["BASELINE_READ_BYTES"], "after_cpu_readback_bytes": values["SHARED_PLAYBACK_READ_BYTES"],
                "one_explicit_cpu_read_bytes": values["ON_DEMAND_READ_BYTES"]},
            "scope": "Actual production before/after captureFrame/readPixels bodies with instrumented GL/decoder stubs, real frame pool/receipts/shared producer classes; no decoder, driver, device FPS or latency claim.",
            "android_java_api_compile": "android-36/source-8", "android_native_api_compile": "arm64-api26/c++20",
            "source_sha256": {name: sha256(source / name) for name in ("MovieTextures.java", "MovieReceipts.java", "VideoSharedTexture.java")},
            "header_sha256": sha256(ROOT / "player/android/video_shared_texture.hpp"),
            "device_accessed": False, "persistent_cache_introduced": False, "evidence": str(folder.relative_to(ROOT)),
        }
        write_json(folder / "report.json", report)
        write_json(ROOT / "reports/video_shared_texture_tests.json", report)
        print(json.dumps(report, indent=2))
    finally:
        for path in folder.rglob("*"):
            if path.is_file() and path.suffix in (".class", ".obj", ".o", ".exe"):
                path.unlink()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
