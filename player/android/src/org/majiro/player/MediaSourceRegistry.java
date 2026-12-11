package org.majiro.player;

import android.content.Context;
import android.media.MediaExtractor;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Set;
import java.util.UUID;

/** Seekable media sources behind the legacy native path string ABI. */
final class MediaSourceRegistry {
    private static final int MAX_SOURCES = 64;
    private static final LinkedHashMap<String, Source> sources =
        new LinkedHashMap<String, Source>(16, .75f, true);
    private static final Set<String> linkDirectories = new HashSet<String>();
    private static final String LINK_PREFIX = "source-" + UUID.randomUUID().toString().replace("-", "") + "-";
    private static long sequence;

    private interface Target<T> {
        void path(T target, String path) throws Exception;
        void uri(T target, Context context, Uri uri) throws Exception;
        void region(T target, java.io.FileDescriptor descriptor, long offset, long length) throws Exception;
    }

    private static final class Source {
        final String nativePath;
        final long nativeSize;
        final Uri uri;
        final long offset;
        final long length;
        final ParcelFileDescriptor descriptor;
        final File link;
        int leases;
        boolean registered = true;
        boolean disposed;

        Source(String nativePath, long nativeSize, Uri uri, long offset, long length,
               ParcelFileDescriptor descriptor, File link) {
            this.nativePath = nativePath;
            this.nativeSize = nativeSize;
            this.uri = uri;
            this.offset = offset;
            this.length = length;
            this.descriptor = descriptor;
            this.link = link;
        }
    }

    static final class Lease implements Closeable {
        private Source source;
        private final boolean cachePin;
        private Lease(Source source, boolean cachePin) {
            this.source = source;
            this.cachePin = cachePin;
        }
        private Source source() {
            if (source == null) throw new IllegalStateException("media source lease closed");
            return source;
        }
        String path() { return source().nativePath; }
        boolean direct() {
            Source owner = source();
            return owner.uri != null || owner.descriptor != null;
        }
        private <T> void apply(Context context, T target, Target<T> operation) throws Exception {
            Source owner = source();
            if (owner.uri != null) {
                operation.uri(target, context, owner.uri);
                return;
            }
            if (owner.descriptor == null) {
                operation.path(target, owner.nativePath);
                return;
            }
            ParcelFileDescriptor duplicated = ParcelFileDescriptor.dup(owner.descriptor.getFileDescriptor());
            try {
                operation.region(target, duplicated.getFileDescriptor(), owner.offset, owner.length);
            } finally {
                duplicated.close();
            }
        }
        void set(MediaPlayer player, Context context) throws Exception {
            apply(context, player, new Target<MediaPlayer>() {
                @Override public void path(MediaPlayer target, String path) throws IOException { target.setDataSource(path); }
                @Override public void uri(MediaPlayer target, Context context, Uri uri) throws IOException {
                    target.setDataSource(context, uri);
                }
                @Override public void region(MediaPlayer target, java.io.FileDescriptor descriptor,
                                             long offset, long length) throws IOException {
                    target.setDataSource(descriptor, offset, length);
                }
            });
        }
        void set(MediaMetadataRetriever metadata, Context context) throws Exception {
            apply(context, metadata, new Target<MediaMetadataRetriever>() {
                @Override public void path(MediaMetadataRetriever target, String path) {
                    target.setDataSource(path);
                }
                @Override public void uri(MediaMetadataRetriever target, Context context, Uri uri) {
                    target.setDataSource(context, uri);
                }
                @Override public void region(MediaMetadataRetriever target, java.io.FileDescriptor descriptor,
                                             long offset, long length) {
                    target.setDataSource(descriptor, offset, length);
                }
            });
        }
        void set(MediaExtractor extractor, Context context) throws Exception {
            apply(context, extractor, new Target<MediaExtractor>() {
                @Override public void path(MediaExtractor target, String path) throws IOException {
                    target.setDataSource(path);
                }
                @Override public void uri(MediaExtractor target, Context context, Uri uri) throws IOException {
                    target.setDataSource(context, uri, null);
                }
                @Override public void region(MediaExtractor target, java.io.FileDescriptor descriptor,
                                             long offset, long length) throws IOException {
                    target.setDataSource(descriptor, offset, length);
                }
            });
        }
        @Override public void close() {
            Source owner;
            synchronized (this) {
                if (source == null) return;
                owner = source;
                source = null;
            }
            synchronized (MediaSourceRegistry.class) {
                if (cachePin) MediaCache.unpin(owner.nativePath);
                if (--owner.leases == 0 && !owner.registered) dispose(owner);
            }
        }
    }

    private static String suffix(String name) {
        String lower = name.toLowerCase(Locale.ROOT);
        int dot = lower.lastIndexOf('.');
        String suffix = dot < 0 ? ".bin" : lower.substring(dot);
        return suffix.matches("\\.[a-z0-9]{1,8}") ? suffix : ".bin";
    }

    private static File link(File cacheRoot, String name, ParcelFileDescriptor descriptor,
                             long sequence) throws IOException {
        File directory = new File(cacheRoot, "media-direct");
        if (!directory.isDirectory() && !directory.mkdirs() && !directory.isDirectory())
            throw new IOException("cannot create direct media directory");
        if (linkDirectories.add(directory.getAbsolutePath())) {
            // Playback runs in one game process. Force-stop can leave links
            // from that process after all of its descriptors have closed.
            File[] stale = directory.listFiles((parent, file) -> file.startsWith("source-"));
            if (stale != null) for (File file : stale) {
                if (Files.isSymbolicLink(file.toPath())) try {
                    Files.deleteIfExists(file.toPath());
                } catch (IOException ignored) {}
            }
        }
        File link = new File(directory, LINK_PREFIX + sequence + suffix(name));
        try {
            Os.symlink("/proc/self/fd/" + descriptor.getFd(), link.getAbsolutePath());
        } catch (Exception error) {
            throw new IOException("cannot link direct media descriptor", error);
        }
        return link;
    }

    private static String register(Source source) {
        synchronized (MediaSourceRegistry.class) {
            sources.put(source.nativePath, source);
            Iterator<Source> iterator = sources.values().iterator();
            while (sources.size() > MAX_SOURCES && iterator.hasNext()) {
                Source oldest = iterator.next();
                if (oldest.leases != 0) continue;
                iterator.remove();
                oldest.registered = false;
                dispose(oldest);
            }
            return source.nativePath;
        }
    }

    private static long nextSequence() {
        if (sequence == Long.MAX_VALUE) throw new IllegalStateException("media source sequence exhausted");
        return ++sequence;
    }

    static synchronized String loose(Context context, File cacheRoot, Uri uri,
                                     String filePath, ParcelFileDescriptor descriptor,
                                     long size) throws IOException {
        if (filePath != null) {
            Source source = new Source(filePath, size, uri, 0, size, null, null);
            return register(source);
        }
        if (descriptor == null) throw new IOException("loose media descriptor unavailable");
        long id = nextSequence();
        File link;
        try {
            link = link(cacheRoot, uri.toString(), descriptor, id);
        } catch (Exception failure) {
            if (failure instanceof IOException) throw (IOException)failure;
            throw new IOException("cannot publish loose media descriptor", failure);
        }
        return register(new Source(link.getAbsolutePath(), size, uri, 0, size, descriptor, link));
    }

    static synchronized String region(File cacheRoot, String name, ParcelFileDescriptor descriptor,
                                      long offset, long length, long size) throws IOException {
        long id = nextSequence();
        File link;
        try {
            link = link(cacheRoot, name, descriptor, id);
        } catch (Exception failure) {
            if (failure instanceof IOException) throw (IOException)failure;
            throw new IOException("cannot publish archive media descriptor", failure);
        }
        return register(new Source(link.getAbsolutePath(), size, null, offset, length, descriptor, link));
    }

    static synchronized Lease acquire(String path) {
        Source source = sources.get(path);
        if (source == null) {
            source = new Source(path, -1, null, 0, -1, null, null);
            source.registered = false;
        }
        ++source.leases;
        return new Lease(source, !source.registered && MediaCache.pin(path));
    }

    static synchronized boolean directPath(String path) {
        Source source = sources.get(path);
        return source != null && source.registered && (source.uri != null || source.descriptor != null);
    }

    static synchronized boolean managedPath(String path) {
        File file = new File(path).getAbsoluteFile();
        File parent = file.getParentFile();
        return parent != null && linkDirectories.contains(parent.getAbsolutePath());
    }

    static synchronized boolean valid(String path, long expectedSize) {
        Source source = sources.get(path);
        if (source == null || !source.registered || source.nativeSize != expectedSize) return false;
        File file = new File(source.nativePath);
        return file.isFile() && file.length() == expectedSize;
    }

    private static void dispose(Source source) {
        if (source.disposed) return;
        source.disposed = true;
        if (source.link != null) try {
            Files.deleteIfExists(source.link.toPath());
        } catch (IOException ignored) {}
        if (source.descriptor != null) try { source.descriptor.close(); } catch (IOException ignored) {}
    }

    static synchronized void clear() {
        ArrayList<Source> pending = new ArrayList<Source>(sources.values());
        sources.clear();
        for (Source source : pending) {
            source.registered = false;
            if (source.leases == 0) dispose(source);
        }
    }

    static synchronized int registeredCount() { return sources.size(); }
    private MediaSourceRegistry() {}
}
