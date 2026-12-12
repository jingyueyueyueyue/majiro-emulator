package org.majiro.player;
import java.io.File;
import java.nio.file.Files;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Arrays;

public final class SaveChunkIOChecks {
    static void check(boolean value,String why){if(!value)throw new AssertionError(why);}
    static void invalid(byte[] bytes)throws Exception {
        try{SaveChunkIO.decode(bytes);throw new AssertionError("damaged chunk accepted");}
        catch(java.io.IOException expected){}
    }
    static void transport(File file,byte[] raw,boolean packed)throws Exception {
        byte[] tagged=SaveChunkIO.read(file,true);
        check(tagged.length==raw.length+1&&tagged[raw.length]==(packed?1:0),"incorrect storage flag");
        check(Arrays.equals(Arrays.copyOf(tagged,raw.length),raw),"storage altered logical bytes");
        check(Arrays.equals(SaveChunkIO.read(file),raw),"legacy reader exposed the transport flag");
    }
    public static void main(String[] args)throws Exception {
        if(args.length==2 && args[0].equals("--compact-directory")) {
            long before=0,after=0;int count=0;
            File[] files=new File(args[1]).listFiles(f->f.getName().matches("[0-9a-f]{64}\\.mjb"));
            if(files==null)throw new java.io.IOException("probe directory missing");
            for(File file:files){byte[] original=SaveChunkIO.read(file);before+=file.length();SaveChunkIO.compact(file);
                after+=file.length();count++;check(Arrays.equals(original,SaveChunkIO.read(file)),"cold compaction changed payload");}
            System.out.println("{\"chunks\":"+count+",\"before_bytes\":"+before+",\"after_bytes\":"+after+",\"cold_reads_verified\":true}");return;
        }
        File root=new File(args[0]);Files.createDirectories(root.toPath());
        byte[] raw=new byte[56000];Arrays.fill(raw,(byte)'7');
        byte[] packed=SaveChunkIO.encode(raw);
        check(packed.length<raw.length/20,"compression did not reduce a repetitive chunk");
        check(Arrays.equals(raw,SaveChunkIO.decode(packed)),"compressed bytes changed");
        check(Arrays.equals(raw,SaveChunkIO.decode(raw)),"legacy bytes changed");
        byte[] random=new byte[60000];new java.util.Random(42).nextBytes(random);
        check(Arrays.equals(random,SaveChunkIO.decode(SaveChunkIO.encode(random))),"raw fallback changed");
        File binary=new File(root,"binary.mjb");
        for(byte[] bytes:new byte[][]{new byte[0],new byte[]{0,-1,-128,10,0},random}){
            SaveChunkIO.replace(binary,SaveChunkIO.encode(bytes));
            transport(binary,bytes,false);
        }
        byte[] reserved="MJBZ0001".getBytes(StandardCharsets.US_ASCII);
        SaveChunkIO.replace(binary,SaveChunkIO.encode(reserved));
        transport(binary,reserved,true);
        for(byte[] bad:new byte[][]{Arrays.copyOf(packed,11),Arrays.copyOf(packed,packed.length-1),
                                    Arrays.copyOf(packed,packed.length+1),new byte[60001]}){
            Files.write(binary.toPath(),bad);
            try{SaveChunkIO.read(binary,true);throw new AssertionError("invalid tagged read accepted");}
            catch(java.io.IOException expected){}
        }
        for(int cut:new int[]{8,11,packed.length-1})invalid(Arrays.copyOf(packed,cut));
        byte[] changed=packed.clone();changed[changed.length-1]^=1;invalid(changed);
        invalid(Arrays.copyOf(packed,packed.length+1));
        changed=packed.clone();changed[8]=127;invalid(changed);
        StringBuilder key=new StringBuilder();
        for(byte b:MessageDigest.getInstance("SHA-256").digest(raw))key.append(String.format("%02x",b&255));
        File file=new File(root,key+".mjb");Files.write(file.toPath(),raw);
        transport(file,raw,false);
        check(SaveChunkIO.compact(file)==raw.length-packed.length,"wrong migration size");
        transport(file,raw,true);
        check(Arrays.equals(SaveChunkIO.read(file),raw),"cold migrated read changed");
        check(SaveChunkIO.compact(file)==0,"compaction is not idempotent");
        check(SaveChunkIO.compact(file,true)==0&&Arrays.equals(Files.readAllBytes(file.toPath()),packed),
              "a verified compressed chunk was rewritten during the sweep");
        Files.write(file.toPath(),random);
        try{SaveChunkIO.compact(file,true);throw new AssertionError("unverified raw replacement accepted");}
        catch(java.io.IOException expected){}
        SaveChunkIO.replace(file,SaveChunkIO.encode(random));
        check(Arrays.equals(SaveChunkIO.read(file),random),"atomic replacement changed");
        try{SaveChunkIO.compact(file);throw new AssertionError("hash mismatch accepted");}catch(java.io.IOException expected){}
        File locked=new File(root,"directory.mjb");locked.mkdir();
        try{SaveChunkIO.replace(locked,packed);throw new AssertionError("invalid destination replaced");}catch(java.io.IOException expected){}
        check(!new File(locked+".writing").exists(),"failed publication left a temporary file");
        System.out.println("PASS: old/new bytes, bounded inflation, corruption, hash-checked migration, atomic failure; 56000 -> "+packed.length+" bytes");
    }
}
