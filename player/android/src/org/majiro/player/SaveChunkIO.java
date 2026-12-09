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

/** Disk-only compression: Lua still hashes and reads the original UTF-8 chunk. */
final class SaveChunkIO {
    private static final byte[] MAGIC = {'M','J','B','Z','0','0','0','1'};
    private static final int LIMIT = 60000;

    static byte[] decode(byte[] disk) throws IOException {
        if (disk.length > LIMIT) throw new IOException("save chunk exceeds disk limit");
        if (disk.length < 8 || !Arrays.equals(MAGIC, Arrays.copyOf(disk,8))) return disk;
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
            return Arrays.copyOf(result,length);
        } catch (java.util.zip.DataFormatException error) {
            throw new IOException("damaged compressed save",error);
        } finally { inflater.end(); }
    }
    static byte[] read(File file) throws IOException {
        if (Files.size(file.toPath())>LIMIT) throw new IOException("save chunk exceeds disk limit");
        return decode(Files.readAllBytes(file.toPath()));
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
            return packed.length+16<raw.length ? packed : raw;
        } finally { deflater.end(); }
    }
    static void replace(File file, byte[] disk) throws IOException {
        File pending=new File(file.getPath()+".writing");
        try {
            try (FileOutputStream out=new FileOutputStream(pending)) {out.write(disk);out.getFD().sync();}
            Files.move(pending.toPath(),file.toPath(),StandardCopyOption.ATOMIC_MOVE,StandardCopyOption.REPLACE_EXISTING);
            // Persist the rename as well as the contents (Android/Linux).
            if(!System.getProperty("os.name","").toLowerCase(java.util.Locale.ROOT).contains("windows"))
                try(java.nio.channels.FileChannel directory=java.nio.channels.FileChannel.open(
                    file.getParentFile().toPath(),java.nio.file.StandardOpenOption.READ)){directory.force(true);}
        } finally {Files.deleteIfExists(pending.toPath());}
    }
    static long compact(File file) throws Exception {
        if (Files.size(file.toPath())>LIMIT) throw new IOException("save compaction exceeds disk limit");
        byte[] disk=Files.readAllBytes(file.toPath());
        byte[] raw=decode(disk);StringBuilder hash=new StringBuilder();
        for(byte value:MessageDigest.getInstance("SHA-256").digest(raw))
            hash.append(String.format(java.util.Locale.ROOT,"%02x",value&255));
        if (!file.getName().equals(hash+".mjb")) throw new IOException("save compaction hash mismatch");
        byte[] packed=encode(raw);
        if(packed.length>=disk.length)return 0;
        replace(file,packed);return disk.length-packed.length;
    }
}
