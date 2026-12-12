package org.majiro.player;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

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

    // Put geometry after the tightly packed alpha plane so the native
    // renderer can adopt the JNI byte vector without shifting its pixels.
    static byte[] mask(int width, int height) {
        int pixels = width * height;
        byte[] result = new byte[pixels + 8];
        ByteBuffer.wrap(result, pixels, 8).order(ByteOrder.LITTLE_ENDIAN).putInt(width).putInt(height);
        return result;
    }

    static void downsample(byte[] source, int stride, int width, int height, int quality, byte[] result) {
        if (quality == 1) {
            for (int y = 0; y < height; ++y)
                System.arraycopy(source, y * stride, result, y * width, width);
            return;
        }
        int samples = quality * quality;
        int output = 0;
        for (int y = 0; y < height; ++y) {
            int row = y * quality * stride;
            for (int x = 0; x < width; ++x) {
                int total = 0;
                int at = row + x * quality;
                for (int sy = 0; sy < quality; ++sy, at += stride)
                    for (int sx = 0; sx < quality; ++sx) total += source[at + sx] & 255;
                result[output++] = (byte) ((total + samples / 2) / samples);
            }
        }
    }

    static int[] expand(byte[] mask) {
        int pixels = mask.length - 8;
        ByteBuffer geometry = ByteBuffer.wrap(mask, pixels, 8).order(ByteOrder.LITTLE_ENDIAN);
        int[] result = new int[pixels + 2];
        result[0] = geometry.getInt();
        result[1] = geometry.getInt();
        for (int i = 0; i < pixels; ++i) result[i + 2] = mask[i] & 255;
        return result;
    }
}
