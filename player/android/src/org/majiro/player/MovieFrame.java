package org.majiro.player;

import java.nio.ByteBuffer;

/** One immutable movie snapshot, retained by its session, receipt and leases. */
final class MovieFrame {
    final int width,height,sequence;
    private final MovieFramePool.Slot slot;
    private int references=1;
    private boolean sealed;
    private int[] packed;

    static int byteSize(int width,int height) {
        long count=(long)width*height;
        if(width<=0||height<=0||count>16*1024*1024)
            throw new IllegalArgumentException("movie pixel geometry");
        return (int)count*4;
    }
    MovieFrame(int width,int height,int sequence,MovieFramePool.Slot slot) {
        byteSize(width,height);
        if(sequence<=0)throw new IllegalArgumentException("movie frame sequence");
        this.width=width;this.height=height;this.sequence=sequence;this.slot=slot;
    }
    static MovieFrame packedOwned(int[] pixels) {
        if(pixels==null||pixels.length<4||pixels[2]<=0||
           (long)pixels[0]*pixels[1]+3!=pixels.length)
            throw new IllegalArgumentException("movie frame geometry or sequence");
        MovieFrame frame=new MovieFrame(pixels[0],pixels[1],pixels[2],null);
        frame.packed=pixels;frame.sealed=true;return frame;
    }
    synchronized ByteBuffer writableBuffer() {
        if(sealed||references!=1||slot==null)
            throw new IllegalStateException("movie frame is not writable by its producer");
        ByteBuffer bytes=slot.buffer.duplicate();bytes.clear();bytes.limit(byteSize(width,height));
        return bytes;
    }
    synchronized void seal() {
        if(sealed||references!=1)throw new IllegalStateException("movie frame already published");
        sealed=true;
    }
    private void readable() {
        if(!sealed||references<=0)throw new IllegalStateException("movie frame is not retained");
    }
    synchronized MovieFrame retain() {
        readable();
        if(references==Integer.MAX_VALUE)throw new IllegalStateException("movie frame references exhausted");
        ++references;return this;
    }
    void release() {
        boolean recycle;
        synchronized(this) {
            if(references<=0)throw new IllegalStateException("movie frame released twice");
            recycle=--references==0;
            if(recycle)packed=null;
        }
        if(recycle&&slot!=null)slot.owner.recycle(slot,this);
    }
    synchronized int[] info() {
        readable();return new int[]{width,height,sequence,slot==null?0:1};
    }
    synchronized ByteBuffer directReadOnly() {
        readable();
        if(slot==null)return null;
        ByteBuffer bytes=slot.buffer.asReadOnlyBuffer();bytes.clear();bytes.limit(byteSize(width,height));
        return bytes;
    }
    synchronized int[] arrayReadOnly() {
        readable();
        if(packed==null)packed=MovieFramePixels.pack(slot.buffer,width,height,sequence);
        return packed;
    }
    synchronized int[] copyArray() {return arrayReadOnly().clone();}
    synchronized boolean hasPackedArray(){return packed!=null;}
}
