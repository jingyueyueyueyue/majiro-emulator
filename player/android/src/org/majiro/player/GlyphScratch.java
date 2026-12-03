package org.majiro.player;

import java.nio.ByteBuffer;

/** Scratch storage is thread-local and never backs a published/cached mask. */
final class GlyphScratch {
    private static final int RETAIN_LIMIT=2*1024*1024;
    private static final ThreadLocal<ByteBuffer> buffers=
        ThreadLocal.withInitial(()->ByteBuffer.allocate(0));
    private GlyphScratch(){}

    static ByteBuffer acquire(int bytes){
        if(bytes<0)throw new IllegalArgumentException("glyph scratch size");
        if(bytes>RETAIN_LIMIT)return ByteBuffer.allocate(bytes);
        ByteBuffer buffer=buffers.get();
        if(buffer.capacity()<bytes){
            int capacity=1;
            while(capacity<bytes)capacity<<=1;
            buffer=ByteBuffer.allocate(capacity);buffers.set(buffer);
        }
        buffer.clear();buffer.limit(bytes);
        return buffer;
    }
}
