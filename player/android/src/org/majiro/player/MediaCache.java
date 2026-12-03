package org.majiro.player;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.util.Locale;

/** Rebuildable, content-addressed cache files, published atomically. */
final class MediaCache {
    private static String hex(byte[] bytes) {
        char[] result = new char[bytes.length * 2];
        char[] digits = "0123456789abcdef".toCharArray();
        for (int i = 0; i < bytes.length; ++i) {
            result[i * 2] = digits[(bytes[i] & 255) >>> 4];
            result[i * 2 + 1] = digits[bytes[i] & 15];
        }
        return new String(result);
    }

    private static boolean matches(File file, long expectedSize) {
        return expectedSize >= 0 && file.isFile() && file.length() == expectedSize;
    }

    /** Check availability/length only; gameplay never rehashes cached payloads. */
    static synchronized boolean isValid(File file, long expectedSize) throws Exception {
        String name = file.getName();
        if (expectedSize < 0 || !name.matches("[0-9a-f]{64}\\.[a-z0-9]{1,8}")) return false;
        return matches(file, expectedSize);
    }

    static File materialize(File cacheRoot, String name, byte[] bytes) throws Exception {
        return materialize(cacheRoot, "media", name, bytes);
    }

    static synchronized File materialize(File cacheRoot, String category, String name, byte[] bytes) throws Exception {
        File directory = directory(cacheRoot, category);
        byte[] digest = MessageDigest.getInstance("SHA-256").digest(bytes);
        File destination = destination(directory, name, digest);
        // Resident input already identifies its destination. A healthy cache
        // hit needs no temporary copy, disk write or durability flush.
        if (matches(destination, bytes.length)) return destination;
        File pending = Files.createTempFile(directory.toPath(), "media-", ".writing").toFile();
        try {
            try (FileOutputStream output = new FileOutputStream(pending)) {
                output.write(bytes);
                output.getFD().sync();
            }
            Files.move(pending.toPath(), destination.toPath(),
                    StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            return destination;
        } finally {
            Files.deleteIfExists(pending.toPath());
        }
    }

    private static File directory(File cacheRoot, String category) throws IOException {
        File directory = new File(cacheRoot, category);
        if (!directory.isDirectory() && !directory.mkdirs() && !directory.isDirectory())
            throw new IOException("cannot create media cache: " + directory);
        return directory;
    }

    private static File destination(File directory, String name, byte[] digest) {
        String suffix = name.toLowerCase(Locale.ROOT);
        suffix = suffix.contains(".") ? suffix.substring(suffix.lastIndexOf('.')) : ".bin";
        if (!suffix.matches("\\.[a-z0-9]{1,8}")) suffix = ".bin";
        return new File(directory, hex(digest) + suffix);
    }

    /** Copy through a fixed buffer; media size is independent of the Java heap. */
    static synchronized File materialize(File cacheRoot, String category, String name,
                                        InputStream input, long expectedSize) throws Exception {
        if (expectedSize < -1) throw new IllegalArgumentException("invalid media size");
        File directory = directory(cacheRoot, category);
        MessageDigest hash = MessageDigest.getInstance("SHA-256");
        File pending = Files.createTempFile(directory.toPath(), "media-", ".writing").toFile();
        try {
            long copied = 0;
            File destination;
            try (FileOutputStream output = new FileOutputStream(pending)) {
                byte[] buffer = new byte[65536];
                int count;
                while ((count = input.read(buffer)) != -1) {
                    if (count == 0) throw new IOException("media source made no read progress");
                    if (count > Long.MAX_VALUE - copied ||
                        (expectedSize >= 0 && count > expectedSize - copied))
                        throw new IOException("media source exceeds declared length");
                    output.write(buffer, 0, count);
                    hash.update(buffer, 0, count);
                    copied += count;
                }
                if (expectedSize >= 0 && copied != expectedSize)
                    throw new IOException("media source ended before declared length");
                byte[] digest = hash.digest();
                destination = destination(directory, name, digest);
                // Preserve existing content-addressed names for compatibility.
                // The destination is checked by size without reading it again.
                // Only a new/repaired file needs the expensive durable flush.
                if (matches(destination, copied)) return destination;
                output.getFD().sync();
            }
            Files.move(pending.toPath(), destination.toPath(),
                    StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            return destination;
        } finally {
            Files.deleteIfExists(pending.toPath());
        }
    }
}
