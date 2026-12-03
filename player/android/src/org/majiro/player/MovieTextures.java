package org.majiro.player;

import android.content.Context;
import android.graphics.SurfaceTexture;
import android.net.Uri;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES20;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import tv.danmaku.ijk.media.player.IjkMediaPlayer;
import tv.danmaku.ijk.media.player.IMediaPlayer;

/** IJK -> external texture -> shared GPU frames on one private GL thread.
 * Explicit pixel reads retain the ordinary immutable RGBA page contract.
 */
public final class MovieTextures {
    private static final MediaSessionOwner<Session> sessions=new MediaSessionOwner<Session>();
    private static final MovieReceipts receipts=new MovieReceipts();
    private static volatile int latestGeneration;
    private static volatile boolean background;
    private MovieTextures() {}

    public static int play(Context context, Uri uri, boolean loop,
                                         long from, long to, int volume) throws Exception {
        return play(context,uri,loop,from,to,volume,from);
    }
    public static int play(Context context, Uri uri, boolean loop,
                                         long from, long to, int volume,long position) throws Exception {
        if (from < 0 || (to >= 0 && to <= from))
            throw new IllegalArgumentException("invalid movie range");
        if(position<from||(to>=0&&position>=to))throw new IllegalArgumentException("invalid movie resume position");
        Session next = new Session(context, uri, loop, from, to, volume);
        next.initialPosition=position;
        try{
            boolean accepted=sessions.play(next);
            if(accepted)receipts.ready(next.receipt);
            return accepted?1:0;
        }
        catch(Exception failure){next.fail("movie start: "+failure);next.close();throw failure;}
    }
    public static long position() throws Exception {
        final Session current=sessions.current();
        if(current==null)return 0;
        current.check();
        final CountDownLatch completed=new CountDownLatch(1);
        final long[] value={current.initialPosition};
        final Exception[] failure={null};
        Handler handler=current.handler;
        if(handler==null)return value[0];
        if(!handler.post(()->{
            try{if(!current.closed&&current.player!=null&&current.prepared)
                value[0]=current.player.getCurrentPosition();}
            catch(RuntimeException error){failure[0]=error;}
            finally{completed.countDown();}
        }))throw new IOException("movie position owner closed");
        if(!completed.await(5000,TimeUnit.MILLISECONDS))throw new IOException("movie position query timed out");
        if(failure[0]!=null)throw failure[0];
        return Math.max(0,value[0]);
    }
    public static int status() throws Exception {
        Session current=sessions.current();
        if (current == null) return 0;
        current.check();
        return current.finished ? 0 : 1;
    }
    public static int width() { Session current=sessions.current();return current == null ? 0 : current.width; }
    public static int height() { Session current=sessions.current();return current == null ? 0 : current.height; }
    public static int[] frame() throws Exception {
        Session current=sessions.current();
        if (current == null) return null;
        current.check();
        return current.snapshot();
    }
    public static int[] cpuFrame() throws Exception {
        Session current=sessions.current();
        if(current==null)return null;
        current.check();
        return current.snapshot(true);
    }
    public static int[] sharedFrame() {
        Session current=sessions.current();
        if(current==null)return new int[5];
        int[] info=receipts.status(current.receipt.generation);
        return new int[]{info[0],info[7],info[8],info[6],current.sharedMode?1:0};
    }
    public static void volume(int value) {
        Session current=sessions.current();
        if (current != null) current.volume(value);
    }
    public static void pause() { background=true;Session current=sessions.current();if(current!=null)current.pause(true); }
    public static void resume() { background=false;Session current=sessions.current();if(current!=null)current.pause(false); }
    public static void stop() {
        Session current=sessions.current();
        if(current!=null)receipts.stop(current.receipt);
        sessions.stop();
    }
    public static void stopAndWait() throws Exception {
        Session current=sessions.current();
        if(current!=null)receipts.stop(current.receipt);
        if(!sessions.stopAndAwait(5000))throw new IOException("movie cleanup timed out");
        Session retiring=sessions.retiring();
        if(retiring!=null)retiring.checkClosed();
    }
    // Explicit target-host extension ABI. Receipts survive local-slot removal.
    public static int generation(){Session current=sessions.current();return current==null?latestGeneration:current.receipt.generation;}
    public static int[] receipt(int generation){return receipts.status(generation);}
    public static String receiptError(int generation){return receipts.error(generation);}
    public static void requestStop(int generation) {
        Session current=sessions.current(),retiring=sessions.retiring();
        Session matched=current!=null&&current.receipt.generation==generation?current:
            retiring!=null&&retiring.receipt.generation==generation?retiring:null;
        if(matched==null) {
            if(receipts.status(generation)[4]!=0)return;
            throw new IllegalArgumentException("stale movie stop generation");
        }
        receipts.stop(matched.receipt);
        if(matched==current) {
            if(!sessions.stop(matched))throw new IllegalStateException("movie generation changed before stop");
        }else matched.close();
    }
    public static int acquireFrame(int generation,int afterSequence){
        Session current=sessions.current();
        if(current!=null&&current.receipt.generation==generation&&current.sharedContextOwned)
            try{current.ensurePixels();}catch(Exception failure){throw new IllegalStateException("movie frame materialization",failure);}
        return receipts.acquire(generation,afterSequence);
    }
    public static int[] acquiredFrame(int token){return receipts.frame(token);}
    // Only the native lease importer calls this private view, and it performs
    // a read-only GetIntArrayRegion while the matching lease remains live.
    private static int[] acquiredFrameReadOnly(int token){return receipts.frameReadOnly(token);}
    private static int[] acquiredFrameInfo(int token){return receipts.frameInfo(token);}
    private static ByteBuffer acquiredFrameRgba(int token){return receipts.frameRgba(token);}
    public static void releaseFrame(int generation,int token){receipts.release(generation,token);}
    public static void forgetReceipt(int generation){receipts.forget(generation);}

    private static final class Session implements MediaSessionOwner.Resource {
        final Context context;
        final Uri uri;
        final boolean repeat;
        final long from, requestedEnd;
        final MovieReceipts.Receipt receipt;
        final HandlerThread thread = new HandlerThread("majiro-movie-rgba");
        final CountDownLatch firstFrame = new CountDownLatch(1);
        final CountDownLatch released = new CountDownLatch(1);
        Handler handler;
        IjkMediaPlayer player;
        SurfaceTexture texture;
        Surface surface;
        EGLDisplay display = EGL14.EGL_NO_DISPLAY;
        EGLContext glContext = EGL14.EGL_NO_CONTEXT;
        EGLSurface pbuffer = EGL14.EGL_NO_SURFACE;
        EGLConfig config;
        int textureId, program, sequence, gain;
        int framebuffer,cpuTexture,cpuWidth,cpuHeight;
        VideoSharedTexture shared;
        volatile boolean sharedMode;
        boolean sharedContextOwned;
        int positionAttribute,textureAttribute,transformUniform,samplerUniform;
        volatile int width, height;
        volatile MovieFrame pixels;
        final MovieFramePool framePool=new MovieFramePool(3,32L*1024*1024);
        volatile boolean closed, finished, suspended;
        volatile String error;
        long end,initialPosition;
        boolean seeking, prepared;
        ByteBuffer rgba;
        final float[] transform = new float[16];
        final FloatBuffer quad = ByteBuffer.allocateDirect(16*4).order(ByteOrder.nativeOrder())
            .asFloatBuffer();

        Session(Context context, Uri uri, boolean repeat, long from, long to, int gain) {
            receipt=receipts.begin();latestGeneration=receipt.generation;
            this.context=context; this.uri=uri; this.repeat=repeat;
            this.from=from; this.requestedEnd=to; this.gain=gain;
            this.initialPosition=from;
            quad.put(new float[]{-1,-1,0,0, 1,-1,1,0, -1,1,0,1, 1,1,1,1}).position(0);
        }
        void check() throws IOException { if (error != null) throw new IOException(error); }
        void fail(String why) {
            error=why;receipts.fail(receipt,why); finished=true; firstFrame.countDown();
        }
        @Override public void open() throws Exception {
            synchronized(this) {
                if(closed)return;
                suspended=background;
                thread.start();
                handler=new Handler(thread.getLooper());
            }
            handler.post(new Runnable() { @Override public void run() {
                if(closed)return;
                try {
                    initializeGl();
                    player=IjkVideo.open(context,uri);
                    final IjkMediaPlayer owner=player;
                    player.setSurface(surface);
                    player.setVolume(level(gain),level(gain));
                    player.setOnPreparedListener(new IMediaPlayer.OnPreparedListener() {
                        @Override public void onPrepared(IMediaPlayer ready) {
                            if (closed || owner!=player) return;
                            try {
                                long duration=owner.getDuration();
                                end=requestedEnd<0?duration:Math.min(requestedEnd,duration);
                                if(duration<=0 || from>=end || initialPosition>=end)
                                    throw new IOException("movie range outside duration");
                                resize(owner.getVideoWidth(),owner.getVideoHeight());
                                prepared=true;
                                if(initialPosition>0){seeking=true;owner.seekTo(initialPosition);}
                                else if(!suspended)owner.start();
                                handler.post(rangePoll);
                            } catch(Exception failure) { fail("movie prepare: "+failure); }
                        }
                    });
                    player.setOnSeekCompleteListener(new IMediaPlayer.OnSeekCompleteListener() {
                        @Override public void onSeekComplete(IMediaPlayer completed) {
                            if(closed || owner!=player)return;
                            try{
                                seeking=false;
                                if(!suspended && !finished && prepared)owner.start();
                            }catch(RuntimeException failure){fail("movie seek completion: "+failure);}
                        }
                    });
                    player.setOnCompletionListener(new IMediaPlayer.OnCompletionListener() {
                        @Override public void onCompletion(IMediaPlayer completed) {
                            if(closed || owner!=player)return;
                            try{
                                if(sequence==0){fail("movie decoder completed without a frame");return;}
                                if(repeat)seekStart();else {finished=true;receipts.eof(receipt);}
                            }catch(RuntimeException failure){fail("movie completion: "+failure);}
                        }
                    });
                    player.setOnErrorListener(new IMediaPlayer.OnErrorListener() {
                        @Override public boolean onError(IMediaPlayer failed,int what,int extra) {
                            if(!closed && owner==player)fail("IJK movie decode "+what+"/"+extra);
                            return true;
                        }
                    });
                    player.prepareAsync();
                } catch(Exception failure) { fail("movie startup: "+failure); }
            }});
            int activeWait=0;
            while(!firstFrame.await(100,TimeUnit.MILLISECONDS)) {
                if(closed)return;
                if(!suspended)activeWait+=100;
                if(activeWait>=30000)throw new IOException("movie first-frame timeout");
            }
            if(closed)return;
            check();
            if(sequence==0)throw new IOException("movie decoder produced no frame");
        }
        final Runnable rangePoll = new Runnable() { @Override public void run() {
            if(closed || finished || error!=null)return;
            try {
                if(!suspended && !seeking && player!=null && player.getCurrentPosition()>=end) {
                    if(repeat)seekStart();else {player.pause();finished=true;receipts.eof(receipt);return;}
                }
                handler.postDelayed(this,15);
            } catch(RuntimeException failure) {fail("movie range poll: "+failure);}
        }};
        void seekStart() {
            if(closed || player==null)return;
            seeking=true;
            player.seekTo(from);
        }
        static float level(int value) { return Math.max(0,Math.min(1000,value))/1000f; }
        void volume(final int value) {
            gain=value;
            if(handler!=null)handler.post(new Runnable(){@Override public void run(){
                if(!closed && player!=null)player.setVolume(level(value),level(value));
            }});
        }
        void pause(final boolean value) {
            suspended=value;
            if(handler!=null)handler.post(new Runnable(){@Override public void run(){
                if(closed || player==null || finished || !prepared)return;
                try{
                    if(suspended){if(player.isPlaying())player.pause();}
                    else if(!seeking)player.start();
                }catch(RuntimeException failure){fail("movie lifecycle: "+failure);}
            }});
        }
        int shader(int type,String source) throws IOException {
            int value=GLES20.glCreateShader(type);
            GLES20.glShaderSource(value,source);GLES20.glCompileShader(value);
            int[] ok=new int[1];GLES20.glGetShaderiv(value,GLES20.GL_COMPILE_STATUS,ok,0);
            if(ok[0]==0)throw new IOException("movie shader: "+GLES20.glGetShaderInfoLog(value));
            return value;
        }
        void initializeGl() throws Exception {
            shared=new VideoSharedTexture(receipt.generation);
            sharedMode=sharedContextOwned=shared.open();
            if(sharedContextOwned){
                display=EGL14.eglGetCurrentDisplay();glContext=EGL14.eglGetCurrentContext();
                pbuffer=EGL14.eglGetCurrentSurface(EGL14.EGL_DRAW);
                int[] framebuffers=new int[1];GLES20.glGenFramebuffers(1,framebuffers,0);framebuffer=framebuffers[0];
                if(framebuffer==0)throw new IOException("movie shared framebuffer allocation");
            }else{
            display=EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            int[] version=new int[2];
            if(!EGL14.eglInitialize(display,version,0,version,1))throw new IOException("movie EGL initialize");
            int[] attributes={EGL14.EGL_RED_SIZE,8,EGL14.EGL_GREEN_SIZE,8,EGL14.EGL_BLUE_SIZE,8,
                EGL14.EGL_ALPHA_SIZE,8,EGL14.EGL_RENDERABLE_TYPE,EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE,EGL14.EGL_PBUFFER_BIT,EGL14.EGL_NONE};
            EGLConfig[] configs=new EGLConfig[1];int[] count=new int[1];
            if(!EGL14.eglChooseConfig(display,attributes,0,configs,0,1,count,0)||count[0]==0)
                throw new IOException("movie EGL RGBA config");
            config=configs[0];
            glContext=EGL14.eglCreateContext(display,config,EGL14.EGL_NO_CONTEXT,
                new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION,2,EGL14.EGL_NONE},0);
            createPbuffer(1,1);
            }
            int[] names=new int[1];GLES20.glGenTextures(1,names,0);textureId=names[0];
            GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,textureId);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,GLES20.GL_TEXTURE_MIN_FILTER,GLES20.GL_LINEAR);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,GLES20.GL_TEXTURE_MAG_FILTER,GLES20.GL_LINEAR);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,GLES20.GL_TEXTURE_WRAP_S,GLES20.GL_CLAMP_TO_EDGE);
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,GLES20.GL_TEXTURE_WRAP_T,GLES20.GL_CLAMP_TO_EDGE);
            int vertex=shader(GLES20.GL_VERTEX_SHADER,
                "attribute vec2 p;attribute vec2 t;uniform mat4 m;varying vec2 uv;"
                +"void main(){gl_Position=vec4(p,0.,1.);uv=(m*vec4(t,0.,1.)).xy;}");
            int fragment=shader(GLES20.GL_FRAGMENT_SHADER,
                "#extension GL_OES_EGL_image_external : require\nprecision mediump float;"
                +"varying vec2 uv;uniform samplerExternalOES s;void main(){gl_FragColor=texture2D(s,uv);}");
            program=GLES20.glCreateProgram();GLES20.glAttachShader(program,vertex);
            GLES20.glAttachShader(program,fragment);GLES20.glLinkProgram(program);
            GLES20.glDeleteShader(vertex);GLES20.glDeleteShader(fragment);
            int[] linked=new int[1];GLES20.glGetProgramiv(program,GLES20.GL_LINK_STATUS,linked,0);
            if(linked[0]==0)throw new IOException("movie GL program link");
            positionAttribute=GLES20.glGetAttribLocation(program,"p");
            textureAttribute=GLES20.glGetAttribLocation(program,"t");
            transformUniform=GLES20.glGetUniformLocation(program,"m");
            samplerUniform=GLES20.glGetUniformLocation(program,"s");
            texture=new SurfaceTexture(textureId);
            texture.setOnFrameAvailableListener(new SurfaceTexture.OnFrameAvailableListener(){
                @Override public void onFrameAvailable(SurfaceTexture owner){
                    if(closed || owner!=texture)return;
                    try { captureFrame(); }catch(Exception failure){fail("movie RGBA frame: "+failure);}
                }
            },handler);
            surface=new Surface(texture);
        }
        void createPbuffer(int width,int height) throws IOException {
            EGLSurface next=EGL14.eglCreatePbufferSurface(display,config,
                new int[]{EGL14.EGL_WIDTH,width,EGL14.EGL_HEIGHT,height,EGL14.EGL_NONE},0);
            if(next==EGL14.EGL_NO_SURFACE ||
               !EGL14.eglMakeCurrent(display,next,next,glContext))throw new IOException("movie EGL pbuffer");
            if(pbuffer!=EGL14.EGL_NO_SURFACE)EGL14.eglDestroySurface(display,pbuffer);
            pbuffer=next;
        }
        void resize(int width,int height) throws IOException {
            if(width<=0 || height<=0 || (long)width*height>16*1024*1024)
                throw new IOException("invalid or oversized decoded movie dimensions");
            if(this.width==width && this.height==height)return;
            if(!sharedContextOwned)createPbuffer(width,height);
            this.width=width;this.height=height;
            texture.setDefaultBufferSize(width,height);
        }
        int[] snapshot() throws Exception {
            return snapshot(false);
        }
        int[] snapshot(boolean forceCpu) throws Exception {
            if(!sharedContextOwned){synchronized(this){return closed||pixels==null?null:pixels.copyArray();}}
            if(Thread.currentThread()==thread){
                if(forceCpu)sharedMode=false;
                if(pixels==null&&sequence>0&&!closed)materializeFrame();
                synchronized(this){return closed||pixels==null?null:pixels.copyArray();}
            }
            final CountDownLatch completed=new CountDownLatch(1);
            final Exception[] failure={null};final int[][] result={null};
            Handler owner=handler;if(owner==null)return null;
            if(!owner.post(()->{
                try{
                    // Disable and materialize on the same GL owner. The next
                    // decoder callback must keep publishing real CPU pixels.
                    if(forceCpu)sharedMode=false;
                    if(!closed&&pixels==null&&sequence>0)materializeFrame();
                    synchronized(this){if(!closed&&pixels!=null)result[0]=pixels.copyArray();}
                }catch(Exception error){failure[0]=error;}
                finally{completed.countDown();}
            })){if(closed)return null;throw new IOException("movie snapshot owner closed");}
            if(!completed.await(5000,TimeUnit.MILLISECONDS))throw new IOException("movie snapshot query timed out");
            if(failure[0]!=null)throw failure[0];check();return result[0];
        }
        void ensurePixels() throws Exception {
            if(!sharedContextOwned)return;
            synchronized(this){if(pixels!=null||closed)return;}
            if(Thread.currentThread()==thread){materializeFrame();return;}
            final CountDownLatch completed=new CountDownLatch(1);
            final Exception[] failure={null};
            Handler owner=handler;if(owner==null)return;
            if(!owner.post(()->{
                try{if(!closed&&pixels==null&&sequence>0)materializeFrame();}
                catch(Exception error){failure[0]=error;}
                finally{completed.countDown();}
            }))throw new IOException("movie pixel owner closed");
            if(!completed.await(5000,TimeUnit.MILLISECONDS))throw new IOException("movie pixel query timed out");
            if(failure[0]!=null)throw failure[0];
            check();
        }
        void releaseCurrentFrame() {
            MovieFrame previous;
            synchronized(this){previous=pixels;pixels=null;}
            if(previous!=null)previous.release();
            rgba=null;framePool.close();
        }
        void captureFrame() throws IOException {
            if(width==0 || height==0)resize(player.getVideoWidth(),player.getVideoHeight());
            if(sequence==Integer.MAX_VALUE)throw new IOException("movie frame sequence exhausted");
            if(sharedMode&&!shared.valid())sharedMode=false;
            if(sharedMode){
                int output=shared.writable(width,height);
                // Keep the old OES image and sequence when every slot is held.
                // SurfaceTexture's next callback will latch the newest image.
                if(output==0)return;
                texture.updateTexImage();texture.getTransformMatrix(transform);
                bindOutput(output);drawCurrentFrame();
                if(GLES20.glGetError()!=GLES20.GL_NO_ERROR)throw new IOException("movie shared GPU draw failed");
                shared.publish(output,sequence+1);
                MovieFrame previous;
                synchronized(this){previous=pixels;pixels=null;++sequence;}
                if(previous!=null)previous.release();
                receipts.publishMetadata(receipt,width,height,sequence);firstFrame.countDown();
                return;
            }
            if(!EGL14.eglMakeCurrent(display,pbuffer,pbuffer,glContext))
                throw new IOException("movie fallback EGL context unavailable");
            texture.updateTexImage();texture.getTransformMatrix(transform);
            if(sharedContextOwned)bindCpuOutput();
            drawCurrentFrame();readPixels(sequence+1,false);firstFrame.countDown();
        }
        void bindOutput(int output)throws IOException {
            GLES20.glBindFramebuffer(GLES20.GL_FRAMEBUFFER,framebuffer);
            GLES20.glFramebufferTexture2D(GLES20.GL_FRAMEBUFFER,GLES20.GL_COLOR_ATTACHMENT0,GLES20.GL_TEXTURE_2D,output,0);
            if(GLES20.glCheckFramebufferStatus(GLES20.GL_FRAMEBUFFER)!=GLES20.GL_FRAMEBUFFER_COMPLETE)
                throw new IOException("movie shared framebuffer incomplete");
        }
        void bindCpuOutput()throws IOException {
            if(cpuTexture==0){int[] names=new int[1];GLES20.glGenTextures(1,names,0);cpuTexture=names[0];}
            GLES20.glBindTexture(GLES20.GL_TEXTURE_2D,cpuTexture);
            if(cpuWidth!=width||cpuHeight!=height){
                GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D,0,GLES20.GL_RGBA,width,height,0,GLES20.GL_RGBA,GLES20.GL_UNSIGNED_BYTE,null);
                GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D,GLES20.GL_TEXTURE_MIN_FILTER,GLES20.GL_NEAREST);
                GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D,GLES20.GL_TEXTURE_MAG_FILTER,GLES20.GL_NEAREST);
                cpuWidth=width;cpuHeight=height;
            }
            bindOutput(cpuTexture);
        }
        void materializeFrame()throws IOException {
            if(sequence<=0||closed)return;
            if(!EGL14.eglMakeCurrent(display,pbuffer,pbuffer,glContext))
                throw new IOException("movie pixel EGL context unavailable");
            bindCpuOutput();drawCurrentFrame();readPixels(sequence,true);
        }
        void drawCurrentFrame(){
            GLES20.glViewport(0,0,width,height);GLES20.glUseProgram(program);
            GLES20.glActiveTexture(GLES20.GL_TEXTURE0);
            GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES,textureId);
            int p=positionAttribute,t=textureAttribute;
            quad.position(0);GLES20.glVertexAttribPointer(p,2,GLES20.GL_FLOAT,false,16,quad);
            quad.position(2);GLES20.glVertexAttribPointer(t,2,GLES20.GL_FLOAT,false,16,quad);
            GLES20.glEnableVertexAttribArray(p);GLES20.glEnableVertexAttribArray(t);
            GLES20.glUniformMatrix4fv(transformUniform,1,false,transform,0);
            GLES20.glUniform1i(samplerUniform,0);
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP,0,4);
        }
        void readPixels(int frameSequence,boolean materialized)throws IOException {
            MovieFrame next=framePool.acquire(width,height,frameSequence);
            try {
                ByteBuffer target;
                if(next!=null)target=next.writableBuffer();
                else {
                    int bytes=MovieFrame.byteSize(width,height);
                    if(rgba==null||rgba.capacity()<bytes)rgba=ByteBuffer.allocateDirect(bytes);
                    target=rgba;target.clear();target.limit(bytes);
                }
                GLES20.glReadPixels(0,0,width,height,GLES20.GL_RGBA,GLES20.GL_UNSIGNED_BYTE,target);
                if(GLES20.glGetError()!=GLES20.GL_NO_ERROR)throw new IOException("movie GL readback failed");
                if(next!=null)next.seal();
                else next=MovieFrame.packedOwned(MovieFramePixels.pack(target,width,height,frameSequence));
                if(materialized)receipts.materializeRetained(receipt,next);else receipts.publishRetained(receipt,next);
                MovieFrame previous;
                synchronized(this){previous=pixels;pixels=next;next=null;sequence=frameSequence;}
                if(previous!=null)previous.release();
                firstFrame.countDown();
            } finally {if(next!=null)next.release();}
        }
        @Override public boolean isClosed(){return closed;}
        @Override public boolean awaitClosed(long timeoutMs) throws InterruptedException {
            return released.await(timeoutMs,TimeUnit.MILLISECONDS);
        }
        @Override public void checkClosed() throws IOException {
            if(released.getCount()!=0)throw new IOException("movie cleanup remains pending");
            check();
        }
        void cleanupFailure(String why,Throwable failure) {
            String detail=why+(failure==null?"":": "+failure);
            error=error==null?detail:error+"; "+detail;receipts.fail(receipt,detail);
        }
        @Override public void close() {
            final Handler owner;
            synchronized(this) {
                if(closed)return;
                closed=true;finished=true;firstFrame.countDown();owner=handler;
                if(owner==null){releaseCurrentFrame();receipts.released(receipt);released.countDown();return;}
            }
            if(!owner.post(new Runnable(){@Override public void run(){
                try {
                    try{if(player!=null)player.setSurface(null);}
                    catch(RuntimeException failure){cleanupFailure("movie decoder surface detach failed",failure);}
                    try{if(player!=null)player.release();}
                    catch(RuntimeException failure){cleanupFailure("movie decoder release failed",failure);}
                    finally{player=null;}
                    try{if(surface!=null)surface.release();}catch(RuntimeException failure){cleanupFailure("movie surface release failed",failure);}
                    finally{surface=null;}
                    try{if(texture!=null)texture.release();}catch(RuntimeException failure){cleanupFailure("movie texture release failed",failure);}
                    finally{texture=null;}
                    if(display!=EGL14.EGL_NO_DISPLAY){
                        try{if(framebuffer!=0)GLES20.glDeleteFramebuffers(1,new int[]{framebuffer},0);}
                        catch(RuntimeException failure){cleanupFailure("movie framebuffer release failed",failure);}
                        try{if(cpuTexture!=0)GLES20.glDeleteTextures(1,new int[]{cpuTexture},0);}
                        catch(RuntimeException failure){cleanupFailure("movie CPU texture release failed",failure);}
                        try{if(program!=0)GLES20.glDeleteProgram(program);}
                        catch(RuntimeException failure){cleanupFailure("movie GL program release failed",failure);}
                        try{if(textureId!=0)GLES20.glDeleteTextures(1,new int[]{textureId},0);}
                        catch(RuntimeException failure){cleanupFailure("movie GL texture release failed",failure);}
                        if(GLES20.glGetError()!=GLES20.GL_NO_ERROR)cleanupFailure("movie GL resource release failed",null);
                        if(sharedContextOwned){shared.close();sharedMode=false;}else{
                        if(!EGL14.eglMakeCurrent(display,EGL14.EGL_NO_SURFACE,EGL14.EGL_NO_SURFACE,EGL14.EGL_NO_CONTEXT))
                            cleanupFailure("movie EGL detach failed",null);
                        if(pbuffer!=EGL14.EGL_NO_SURFACE&&!EGL14.eglDestroySurface(display,pbuffer))
                            cleanupFailure("movie EGL surface release failed",null);
                        if(glContext!=EGL14.EGL_NO_CONTEXT&&!EGL14.eglDestroyContext(display,glContext))
                            cleanupFailure("movie EGL context release failed",null);
                        // SDL may own contexts on this same EGLDisplay.
                        // Release only this session's surface/context/thread.
                        if(!EGL14.eglReleaseThread())cleanupFailure("movie EGL thread release failed",null);
                        }
                        display=EGL14.EGL_NO_DISPLAY;
                        glContext=EGL14.EGL_NO_CONTEXT;pbuffer=EGL14.EGL_NO_SURFACE;
                        program=0;textureId=0;
                    }
                } catch(Throwable failure){cleanupFailure("movie cleanup failed",failure);}
                finally {
                    try{releaseCurrentFrame();}catch(Throwable failure){cleanupFailure("movie frame release failed",failure);}
                    try{if(!thread.quitSafely())cleanupFailure("movie GL thread quit rejected",null);}
                    catch(Throwable failure){cleanupFailure("movie GL thread quit failed",failure);}
                    receipts.released(receipt);released.countDown();
                }
            }})) {
                // An undelivered cleanup is not a released decoder. Preserve
                // pending ownership, and expose the actual post rejection.
                cleanupFailure("movie cleanup owner rejected task",null);
            }
        }
    }
}
