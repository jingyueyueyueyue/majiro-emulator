package org.majiro.player;

import java.io.File;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.concurrent.*;

public final class MediaCacheChecks {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        byte[] bytes = new byte[65537];
        for (int i = 0; i < bytes.length; ++i) bytes[i] = (byte)i;
        File cached = MediaCache.materialize(root, "fixture.OGG", bytes);
        check(MediaCache.isValid(cached, bytes.length), "healthy native hit rejected");
        check(!MediaCache.isValid(cached, -1), "negative native size accepted");
        check(!MediaCache.isValid(new File(root, "unhashed.ogg"), bytes.length),
            "unhashed native path accepted");
        check(cached.getName().endsWith(".ogg"), "extension not preserved");
        check(Arrays.equals(bytes, Files.readAllBytes(cached.toPath())), "initial bytes");
        Files.write(cached.toPath(), new byte[7]);
        check(!MediaCache.isValid(cached, bytes.length), "partial native hit accepted");
        File rebuilt = MediaCache.materialize(root, "fixture.ogg", bytes);
        check(!rebuilt.equals(cached) && Arrays.equals(bytes, Files.readAllBytes(rebuilt.toPath())),
              "partial cache not rebuilt with a new path");
        Files.write(cached.toPath(), new byte[bytes.length]);
        check(MediaCache.isValid(cached, bytes.length), "same-size cache must use length-only policy");
        Files.delete(cached.toPath());
        check(!MediaCache.isValid(cached, bytes.length), "evicted native hit accepted");
        // Concurrent extraction must expose complete files and leave no partials.
        java.util.Set<File> paths = new java.util.HashSet<>();
        ExecutorService pool = Executors.newFixedThreadPool(8);
        try {
            java.util.List<Future<File>> jobs = new java.util.ArrayList<>();
            for (int i = 0; i < 32; ++i)
                jobs.add(pool.submit(() -> MediaCache.materialize(root, "fixture.ogg", bytes)));
            for (Future<File> job : jobs) {
                File file = job.get();
                check(paths.add(file) && Arrays.equals(bytes, Files.readAllBytes(file.toPath())), "concurrent publication");
            }
        } finally { pool.shutdownNow(); }
        File font = MediaCache.materialize(root, "private-fonts", "fixture.font", bytes);
        Files.write(font.toPath(), new byte[1]);
        font = MediaCache.materialize(root, "private-fonts", "fixture.font", bytes);
        check(Arrays.equals(bytes, Files.readAllBytes(font.toPath())), "font partial not rebuilt");
        try {
            MediaCache.materialize(root, "blocked", "fixture.ogg", new ByteArrayInputStream(bytes), bytes.length + 1);
            throw new AssertionError("truncated input accepted");
        } catch (IOException expected) {
            check(new File(root, "blocked").list().length == 0, "failed write was published");
        }
        File legacy = new File(new File(root, "media"), "0".repeat(64) + ".ogg");
        Files.write(legacy.toPath(), bytes);
        check(MediaCache.isValid(legacy, bytes.length), "legacy cache filename rejected");
        MediaCache.configure(root, "leases", 3L * bytes.length, 1);
        File playing = MediaCache.materialize(root, "leases", "playing.ogg", bytes);
        check(MediaCache.pin(playing.getAbsolutePath()), "playing file could not be pinned");
        File next = MediaCache.materialize(root, "leases", "next.ogg", bytes);
        check(playing.isFile() && next.isFile(), "active file or new publication was evicted");
        MediaCache.unpin(playing.getAbsolutePath());
        MediaCache.materialize(root, "leases", "third.ogg", bytes);
        check(!playing.exists() && !next.exists(), "released file retained beyond LRU bound");
        try (java.util.stream.Stream<java.nio.file.Path> files = Files.walk(root.toPath())) {
            check(files.noneMatch(p -> p.getFileName().toString().endsWith(".writing")), "temporary file leaked");
        }
        System.out.println("{\"status\":\"passed\",\"checks\":" + checks + "}");
    }
}
