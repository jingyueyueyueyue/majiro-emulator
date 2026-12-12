package org.majiro.player;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.zip.Deflater;
import java.util.zip.Inflater;

/** Disk-only compression: Lua hashes and reads the original chunk bytes. */
final class SaveChunkIO {
    private static final byte[] MAGIC = {'M','J','B','Z','0','0','0','1'};
    private static final int LIMIT = 60000;

    private static boolean compressed(byte[] disk) {
        if (disk.length < MAGIC.length) return false;
        for (int i=0;i<MAGIC.length;i++) if (disk[i]!=MAGIC[i]) return false;
        return true;
    }
    static byte[] decode(byte[] disk) throws IOException {
        return decode(disk,false);
    }
    private static byte[] decode(byte[] disk,boolean tagged) throws IOException {
        if (disk.length > LIMIT) throw new IOException("save chunk exceeds disk limit");
        if (!compressed(disk)) return tagged ? Arrays.copyOf(disk,disk.length+1) : disk;
        if (disk.length < 12) throw new IOException("truncated compressed save header");
        int length=ByteBuffer.wrap(disk,8,4).getInt();
        if (length<0 || length>LIMIT) throw new IOException("invalid compressed save length");
        Inflater inflater=new Inflater();
        try {
            inflater.setInput(disk,12,disk.length-12);
            byte[] result=new byte[length+1]; int offset=0;
            while (!inflater.finished() && offset<result.length) {
                int count=inflater.inflate(result,offset,result.length-offset);
                if (count==0 && !inflater.finished()) throw new IOException("incomplete compressed save stream");
                offset+=count;
            }
            if (!inflater.finished() || offset!=length || inflater.getRemaining()!=0)
                throw new IOException("compressed save size or stream mismatch");
            // Only after validating the stream can JNI reuse the overrun
            // sentinel as a representation flag. Raw chunks end in flag 0.
            if (tagged) { result[length]=1; return result; }
            return Arrays.copyOf(result,length);
        } catch (java.util.zip.DataFormatException error) {
            throw new IOException("damaged compressed save",error);
        } finally { inflater.end(); }
    }
    static byte[] read(File file) throws IOException {
        return read(file,false);
    }
    static byte[] read(File file,boolean tagged) throws IOException {
        if (Files.size(file.toPath())>LIMIT) throw new IOException("save chunk exceeds disk limit");
        return decode(Files.readAllBytes(file.toPath()),tagged);
    }
    static byte[] encode(byte[] raw) throws IOException {
        if (raw.length>LIMIT) throw new IOException("save chunk exceeds logical limit");
        Deflater deflater=new Deflater(Deflater.BEST_SPEED);
        try {
            deflater.setInput(raw);deflater.finish();
            byte[] block=new byte[4096];ByteArrayOutputStream out=new ByteArrayOutputStream();
            out.write(MAGIC);out.write(ByteBuffer.allocate(4).putInt(raw.length).array());
            while (!deflater.finished()) { int count=deflater.deflate(block);out.write(block,0,count); }
            byte[] packed=out.toByteArray();
            // A binary payload may start with the reserved compression header.
            if (compressed(raw)) {
                if (packed.length>LIMIT) throw new IOException("escaped save chunk exceeds disk limit");
                return packed;
            }
            return packed.length+16<raw.length ? packed : raw;
        } finally { deflater.end(); }
    }
    static void replace(File file, byte[] disk) throws IOException {
        File pending=new File(file.getPath()+".writing");
        try {
            try (FileOutputStream out=new FileOutputStream(pending)) {out.write(disk);out.getFD().sync();}
            Files.move(pending.toPath(),file.toPath(),StandardCopyOption.ATOMIC_MOVE,StandardCopyOption.REPLACE_EXISTING);
            // save_write fsyncs the parent after every publication. Compaction
            // replaces an existing object with the same verified payload, so
            // neither caller needs another directory flush inside this method.
        } finally {Files.deleteIfExists(pending.toPath());}
    }
    static String sha256(byte[] data) throws java.security.NoSuchAlgorithmException {
        byte[] digest=MessageDigest.getInstance("SHA-256").digest(data);
        char[] result=new char[digest.length*2];
        final String digits="0123456789abcdef";
        for(int i=0;i<digest.length;i++){
            result[i*2]=digits.charAt((digest[i]&255)>>>4);
            result[i*2+1]=digits.charAt(digest[i]&15);
        }
        return new String(result);
    }
    static long compact(File file) throws Exception {
        return compact(file,false);
    }
    static long compact(File file,boolean verifiedSweep) throws Exception {
        if (Files.size(file.toPath())>LIMIT) throw new IOException("save compaction exceeds disk limit");
        byte[] disk=Files.readAllBytes(file.toPath());
        // The mark pass verified every reachable object before sweeping.
        // Already compressed files need no transformation or second digest.
        if(verifiedSweep&&compressed(disk))return 0;
        byte[] raw=decode(disk);
        if (!file.getName().equals(sha256(raw)+".mjb")) throw new IOException("save compaction hash mismatch");
        // decode returns the input array for a legacy raw chunk. Compressed
        // chunks have already passed both inflation and content verification.
        if(raw!=disk)return 0;
        byte[] packed=encode(raw);
        if(packed.length>=disk.length)return 0;
        replace(file,packed);return disk.length-packed.length;
    }
}
