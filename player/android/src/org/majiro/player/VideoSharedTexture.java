package org.majiro.player;

/** Native shared EGL producer. All calls belong to the movie GL owner thread.
 * Three shared 2D slots keep acquired presenter frames immutable. Unsupported
 * contexts retain the existing RGBA path; no persistent cache is introduced.
 */
final class VideoSharedTexture {
    interface Backend {
        boolean open(int generation);
        default boolean valid(int generation){return true;}
        int writable(int generation,int width,int height);
        void publish(int generation,int texture,int sequence);
        void close(int generation);
    }
    private static final Backend NATIVE=new Backend(){
        public boolean open(int generation){return nativeOpen(generation);}
        public boolean valid(int generation){return nativeValid(generation);}
        public int writable(int generation,int width,int height){return nativeWritable(generation,width,height);}
        public void publish(int generation,int texture,int sequence){nativePublish(generation,texture,sequence);}
        public void close(int generation){nativeClose(generation);}
    };
    final int generation;
    private final Backend backend;
    private boolean opened,closed;
    private int writing,lastSequence;
    VideoSharedTexture(int generation){this(generation,NATIVE);}
    VideoSharedTexture(int generation,Backend backend){
        if(generation<=0||backend==null)throw new IllegalArgumentException("shared movie generation or backend");
        this.generation=generation;this.backend=backend;
    }
    boolean open(){
        if(closed||opened)throw new IllegalStateException("shared movie already opened or closed");
        try{opened=backend.open(generation);}catch(UnsatisfiedLinkError unavailable){opened=false;}
        return opened;
    }
    int writable(int width,int height){
        if(!opened||closed||writing!=0)throw new IllegalStateException("shared movie producer unavailable");
        if(width<=0||height<=0||(long)width*height>16*1024*1024)
            throw new IllegalArgumentException("shared movie dimensions");
        return writing=backend.writable(generation,width,height);
    }
    boolean valid(){return opened&&!closed&&backend.valid(generation);}
    long shareEpoch(){
        if(!opened||closed||backend!=NATIVE)return 0;
        try{return nativeShareEpoch(generation);}
        catch(UnsatisfiedLinkError olderLibrary){return 0;}
    }
    void publish(int texture,int sequence){
        if(closed||!opened||texture==0||texture!=writing||sequence<=lastSequence)
            throw new IllegalStateException("stale shared movie publication");
        backend.publish(generation,texture,sequence);lastSequence=sequence;writing=0;
    }
    void close(){
        if(closed)return;closed=true;writing=0;
        if(opened){backend.close(generation);opened=false;}
    }
    private static native boolean nativeOpen(int generation);
    private static native boolean nativeValid(int generation);
    private static native long nativeShareEpoch(int generation);
    private static native int nativeWritable(int generation,int width,int height);
    private static native void nativePublish(int generation,int texture,int sequence);
    private static native void nativeClose(int generation);
}
