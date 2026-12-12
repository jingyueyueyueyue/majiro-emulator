package org.majiro.player;

import java.util.Arrays;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;

/** Bounded LRU for complete line masks. Ink bounds are shared by the whole line. */
final class GlyphCache {
    static final class Key {
        private final Object face;
        private final String message;
        private final int height, quality;
        private final boolean local, boxed;
        private final int[] advances;
        private final int hash;

        Key(Object face, boolean local, int height, int quality, int[] steps, String message, boolean boxed) {
            this.face = face;
            this.local = local;
            this.height = height;
            this.quality = quality;
            this.message = message;
            this.boxed = boxed;
            // Box height and alignment affect destination placement only.
            advances = boxed ? Arrays.copyOf(steps, 2) : steps.clone();
            int value = 31 * System.identityHashCode(face) + message.hashCode();
            value = 31 * value + height;
            value = 31 * value + quality;
            value = 31 * value + (local ? 1 : 0);
            value = 31 * value + (boxed ? 1 : 0);
            hash = 31 * value + Arrays.hashCode(advances);
        }

        @Override public int hashCode() { return hash; }
        @Override public boolean equals(Object other) {
            if (!(other instanceof Key)) return false;
            Key key = (Key) other;
            return face == key.face && local == key.local && height == key.height && quality == key.quality
                && boxed == key.boxed && message.equals(key.message) && Arrays.equals(advances, key.advances);
        }

        long cost(byte[] pixels) {
            return pixels.length + 2L * message.length() + 4L * advances.length;
        }
    }

    private final LinkedHashMap<Key, byte[]> entries = new LinkedHashMap<>(32, .75f, true);
    private final int entryLimit;
    private final long byteLimit;
    private long bytes;

    GlyphCache(int entryLimit, long byteLimit) {
        if (entryLimit <= 0 || byteLimit < 0) throw new IllegalArgumentException("glyph cache budget");
        this.entryLimit = entryLimit;
        this.byteLimit = byteLimit;
    }

    synchronized byte[] get(Key key) { return entries.get(key); }

    synchronized void put(Key key, byte[] pixels) {
        long size = key.cost(pixels);
        if (size > byteLimit) return;
        byte[] previous = entries.remove(key);
        if (previous != null) bytes -= key.cost(previous);
        if (entries.size() >= entryLimit || bytes + size > byteLimit) {
            Iterator<Map.Entry<Key, byte[]>> it = entries.entrySet().iterator();
            while (entries.size() >= entryLimit || bytes + size > byteLimit) {
                Map.Entry<Key, byte[]> oldest = it.next();
                bytes -= oldest.getKey().cost(oldest.getValue());
                it.remove();
            }
        }
        entries.put(key, pixels);
        bytes += size;
    }

    synchronized void clear() { entries.clear(); bytes = 0; }
    synchronized long bytes() { return bytes; }
    synchronized int size() { return entries.size(); }
}
