package org.majiro.player;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.ByteArrayInputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.UUID;
import java.util.regex.Pattern;

/** Rebuildable decoder files, published atomically and bounded by LRU. */
final class MediaCache {
    private static final long MIB = 1024L * 1024L;
    private static final int DEFAULT_ENTRIES = 128;
    private static final Map<String, State> states = new HashMap<String, State>();
    private static final Map<String, Limit> configured = new HashMap<String, Limit>();
    private static final Map<String, Integer> pins = new HashMap<>();
    private static final Pattern CACHE_NAME = Pattern.compile("(?:m-[0-9a-f]{32}|[0-9a-f]{64})\\.[a-z0-9]{1,8}");
    private static long evictions;

    private static final class Limit {
        final long bytes;
        final int entries;
        Limit(long bytes, int entries) {
            if (bytes <= 0 || entries <= 0) throw new IllegalArgumentException("media cache bounds");
            this.bytes = bytes;
            this.entries = entries;
        }
    }
    private static final class Entry {
        final File file;
        long bytes;
        Entry(File file, long bytes) { this.file = file; this.bytes = bytes; }
    }
    private static final class State {
        final File directory;
        final LinkedHashMap<String, Entry> recent = new LinkedHashMap<String, Entry>(16, .75f, true);
        long bytes;
        State(File directory) {
            this.directory = directory;
            File[] files = directory.listFiles();
            if (files == null) return;
            ArrayList<File> ordered = new ArrayList<File>();
            Collections.addAll(ordered, files);
            Collections.sort(ordered, new Comparator<File>() {
                @Override public int compare(File left, File right) {
                    int time = Long.compare(left.lastModified(), right.lastModified());
                    return time != 0 ? time : left.getName().compareTo(right.getName());
                }
            });
            for (File file : ordered) if (cacheName(file.getName()) && file.isFile()) {
                Entry entry = new Entry(file, file.length());
                recent.put(file.getAbsolutePath(), entry);
                bytes += entry.bytes;
            }
        }
    }

    static boolean cacheName(String name) {
        return CACHE_NAME.matcher(name).matches();
    }
    private static boolean matches(File file, long expectedSize) {
        return expectedSize >= 0 && file.isFile() && file.length() == expectedSize;
    }
    private static Limit limit(File directory, String category) {
        Limit override = configured.get(directory.getAbsolutePath());
        if (override != null) return override;
        return new Limit(("private-fonts".equals(category) ? 64 : 256) * MIB, DEFAULT_ENTRIES);
    }
    private static State state(File directory) {
        String path = directory.getAbsolutePath();
        State state = states.get(path);
        if (state == null) {
            state = new State(directory);
            states.put(path, state);
        }
        return state;
    }
    private static void touch(State state, File file, long bytes) {
        String path = file.getAbsolutePath();
        Entry previous = state.recent.remove(path);
        if (previous != null) state.bytes -= previous.bytes;
        Entry entry = new Entry(file, bytes);
        state.recent.put(path, entry);
        state.bytes += bytes;
    }
    private static void trim(State state, Limit limit, String newest) throws IOException {
        java.util.Iterator<Entry> iterator = state.recent.values().iterator();
        while ((state.bytes > limit.bytes || state.recent.size() > limit.entries) && iterator.hasNext()) {
            Entry oldest = iterator.next();
            String path = oldest.file.getAbsolutePath();
            if (path.equals(newest) || pins.containsKey(path)) continue;
            if (oldest.file.exists() && !oldest.file.delete())
                throw new IOException("cannot evict media cache file: " + oldest.file);
            iterator.remove();
            state.bytes -= oldest.bytes;
            ++evictions;
        }
    }
    private static void accept(State state, Limit limit, File file, long bytes) throws IOException {
        touch(state, file, bytes);
        trim(state, limit, file.getAbsolutePath());
    }

    static synchronized void configure(File cacheRoot, String category, long maxBytes,
                                       int maxEntries) throws IOException {
        File directory = directory(cacheRoot, category);
        Limit limit = new Limit(maxBytes, maxEntries);
        configured.put(directory.getAbsolutePath(), limit);
        trim(state(directory), limit, null);
    }
    static synchronized long evictionCount() { return evictions; }
    static synchronized long trackedBytes() {
        long result = 0;
        for (State state : states.values()) result += state.bytes;
        return result;
    }

    /** Check availability/length only; gameplay never rehashes cached payloads. */
    static synchronized boolean isValid(File file, long expectedSize) throws Exception {
        file = file.getAbsoluteFile();
        if (expectedSize < 0 || !cacheName(file.getName()) || !matches(file, expectedSize)) return false;
        State state = states.get(file.getParentFile().getAbsolutePath());
        if (state != null && state.recent.containsKey(file.getAbsolutePath()))
            touch(state, file, expectedSize);
        return true;
    }

    static synchronized boolean pin(String path) {
        File file = new File(path).getAbsoluteFile();
        File parent = file.getParentFile();
        State state = parent == null ? null : states.get(parent.getAbsolutePath());
        if (state == null || !state.recent.containsKey(file.getAbsolutePath())) return false;
        pins.merge(file.getAbsolutePath(), 1, Integer::sum);
        return true;
    }

    static synchronized void unpin(String path) {
        String absolutePath = new File(path).getAbsolutePath();
        pins.computeIfPresent(absolutePath, (key, count) -> count == 1 ? null : count - 1);
    }

    static File materialize(File cacheRoot, String name, byte[] bytes) throws Exception {
        return materialize(cacheRoot, "media", name, bytes);
    }

    static File materialize(File cacheRoot, String category, String name, byte[] bytes) throws Exception {
        return materialize(cacheRoot, category, name, new ByteArrayInputStream(bytes), bytes.length);
    }

    private static File directory(File cacheRoot, String category) throws IOException {
        File directory = new File(cacheRoot, category);
        if (!directory.isDirectory() && !directory.mkdirs() && !directory.isDirectory())
            throw new IOException("cannot create media cache: " + directory);
        return directory;
    }

    private static File destination(File directory, String name) {
        String suffix = name.toLowerCase(Locale.ROOT);
        suffix = suffix.contains(".") ? suffix.substring(suffix.lastIndexOf('.')) : ".bin";
        if (!suffix.matches("\\.[a-z0-9]{1,8}")) suffix = ".bin";
        return new File(directory, "m-" + UUID.randomUUID().toString().replace("-", "") + suffix);
    }

    /** Copy through a fixed buffer; media size is independent of the Java heap. */
    static synchronized File materialize(File cacheRoot, String category, String name,
                                        InputStream input, long expectedSize) throws Exception {
        if (expectedSize < -1) throw new IllegalArgumentException("invalid media size");
        File directory = directory(cacheRoot, category);
        State state = state(directory);
        Limit limit = limit(directory, category);
        if (expectedSize > limit.bytes) throw new IOException("media exceeds configured cache budget");
        File destination = destination(directory, name);
        File pending = Files.createTempFile(directory.toPath(), "media-", ".writing").toFile();
        try {
            long copied = 0;
            try (FileOutputStream output = new FileOutputStream(pending)) {
                byte[] buffer = new byte[65536];
                int count;
                while ((count = input.read(buffer)) != -1) {
                    if (count == 0) throw new IOException("media source made no read progress");
                    if (count > Long.MAX_VALUE - copied ||
                        (expectedSize >= 0 && count > expectedSize - copied) || count > limit.bytes - copied)
                        throw new IOException("media source exceeds declared length or cache budget");
                    output.write(buffer, 0, count);
                    copied += count;
                }
                if (expectedSize >= 0 && copied != expectedSize)
                    throw new IOException("media source ended before declared length");
            }
            // The native asset cache reuses this path by source name. Spool
            // files are rebuildable, so publication needs only an atomic rename.
            Files.move(pending.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE);
            accept(state, limit, destination, copied);
            return destination;
        } finally {
            Files.deleteIfExists(pending.toPath());
        }
    }
}
