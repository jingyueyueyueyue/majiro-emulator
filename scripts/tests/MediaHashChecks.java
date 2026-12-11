package org.majiro.player;

import java.io.*;
import java.nio.file.*;
import java.security.*;

/** Test-only observers count the production cache's digest and file operations. */
public final class MediaHashChecks {
    static long digestCalls, hashedBytes, readBytes, writeBytes, syncCalls;
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static void reset() { digestCalls=hashedBytes=readBytes=writeBytes=syncCalls=0; }
    public static final class CountingSha extends MessageDigestSpi {
        final MessageDigest delegate;
        public CountingSha() {
            try { delegate=MessageDigest.getInstance("SHA-256", "SUN"); }
            catch (Exception error) { throw new IllegalStateException(error); }
        }
        protected void engineUpdate(byte value) { ++hashedBytes;delegate.update(value); }
        protected void engineUpdate(byte[] bytes,int at,int count) {
            hashedBytes+=count;delegate.update(bytes,at,count);
        }
        protected byte[] engineDigest() { ++digestCalls;return delegate.digest(); }
        protected void engineReset() { delegate.reset(); }
    }
    public static final class CountingProvider extends Provider {
        public CountingProvider() {
            super("MediaHashObserver",1.0,"test-only digest counters");
            put("MessageDigest.SHA-256",CountingSha.class.getName());
        }
    }
    static String snapshot(String name,long elapsed) {
        return "\""+name+"\":{\"sha256_calls\":"+digestCalls+
            ",\"hashed_bytes\":"+hashedBytes+",\"disk_read_bytes\":"+readBytes+
            ",\"disk_write_bytes\":"+writeBytes+",\"fsync_calls\":"+syncCalls+
            ",\"wall_us\":"+(elapsed/1000)+"}";
    }
    static String hex(byte[] bytes) {
        StringBuilder result=new StringBuilder();
        for(byte value:bytes)result.append(String.format("%02x",value&255));
        return result.toString();
    }
    public static void main(String[] args) throws Exception {
        File root=new File(args[0]);root.mkdirs();
        final boolean noPayloadHash=Boolean.parseBoolean(args[1]);
        byte[] bytes=new byte[1024*1024+17];
        for(int i=0;i<bytes.length;++i)bytes[i]=(byte)(i*31+7);
        File directory=new File(root,"media");directory.mkdirs();
        File cached=new File(directory,hex(MessageDigest.getInstance("SHA-256","SUN").digest(bytes))+".ogg");
        Files.write(cached.toPath(),bytes);
        Files.setLastModifiedTime(cached.toPath(),java.nio.file.attribute.FileTime.fromMillis(123456000));
        Security.insertProviderAt(new CountingProvider(),1);
        reset();long start=System.nanoTime();
        check(MediaCache.isValid(cached,bytes.length),"cold hit rejected");
        String cold=snapshot("cold_validation",System.nanoTime()-start);
        reset();start=System.nanoTime();
        for(int i=0;i<1000;++i)check(MediaCache.isValid(cached,bytes.length),"warm hit rejected");
        String warm=snapshot("warm_validation_1000",System.nanoTime()-start);
        check(digestCalls==0&&readBytes==0,"warm validation reread payload");
        reset();start=System.nanoTime();
        for(int i=0;i<16;++i){
            bytes[0]=(byte)(80+i);
            check(MediaCache.isValid(MediaCache.materialize(root,"fixture.OGG",bytes),bytes.length),"resident publication failed");
        }
        String resident=snapshot("resident_misses_16",System.nanoTime()-start);
        check(digestCalls==(noPayloadHash?0:16),"unexpected resident digest count");
        check(readBytes==0&&writeBytes==16L*bytes.length,"unexpected resident disk traffic");
        check(syncCalls==(noPayloadHash?0:16),"unexpected resident fsync count");
        reset();start=System.nanoTime();
        for(int i=0;i<8;++i){
            bytes[0]=(byte)(100+i);
            File file=MediaCache.materialize(root,"media","fixture.ogg",new ByteArrayInputStream(bytes),bytes.length);
            check(MediaCache.isValid(file,bytes.length),"stream publication failed");
        }
        String streaming=snapshot("stream_misses_8",System.nanoTime()-start);
        check(digestCalls==(noPayloadHash?0:8),"unexpected stream digest count");
        check(readBytes==0,"unexpected stream cache read count");
        check(writeBytes==8L*bytes.length,"unexpected streamed source writes");
        check(syncCalls==(noPayloadHash?0:8),"unexpected stream fsync count");
        try(RandomAccessFile damage=new RandomAccessFile(cached,"rw")){
            damage.seek(bytes.length/2);damage.write(42);
        }
        Files.setLastModifiedTime(cached.toPath(),java.nio.file.attribute.FileTime.fromMillis(123459000));
        boolean changedAccepted=MediaCache.isValid(cached,bytes.length);
        check(changedAccepted,"same-size validation boundary changed");
        try(RandomAccessFile damage=new RandomAccessFile(cached,"rw")){damage.setLength(bytes.length-1);}
        check(!MediaCache.isValid(cached,bytes.length),"truncated cache accepted");
        File rebuilt=MediaCache.materialize(root,"fixture.ogg",bytes);
        check(java.util.Arrays.equals(bytes,Files.readAllBytes(rebuilt.toPath())),"truncated cache not rebuilt");
        Files.delete(cached.toPath());
        check(!MediaCache.isValid(cached,bytes.length),"missing cache accepted");
        rebuilt=MediaCache.materialize(root,"fixture.ogg",bytes);
        check(java.util.Arrays.equals(bytes,Files.readAllBytes(rebuilt.toPath())),"missing cache not rebuilt");
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+
            ",\"fixture_bytes\":"+bytes.length+","+cold+","+warm+","+resident+","+streaming+
            ",\"same_size_changed_cache_accepted\":"+changedAccepted+"}");
    }
}

final class HashReadInput extends FileInputStream {
    HashReadInput(File file) throws FileNotFoundException { super(file); }
    @Override public int read(byte[] bytes) throws IOException {
        int result=super.read(bytes);
        if(result>0)MediaHashChecks.readBytes+=result;
        return result;
    }
    @Override public int read(byte[] bytes,int at,int count) throws IOException {
        int result=super.read(bytes,at,count);
        if(result>0)MediaHashChecks.readBytes+=result;
        return result;
    }
}

final class HashWriteOutput extends FileOutputStream {
    HashWriteOutput(File file) throws FileNotFoundException { super(file); }
    @Override public void write(byte[] bytes,int at,int count) throws IOException {
        super.write(bytes,at,count);MediaHashChecks.writeBytes+=count;
    }
    @Override public void write(byte[] bytes) throws IOException {
        super.write(bytes);MediaHashChecks.writeBytes+=bytes.length;
    }
}
