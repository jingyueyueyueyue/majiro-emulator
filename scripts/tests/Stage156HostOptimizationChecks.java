package org.majiro.player;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Map;
import java.util.regex.Pattern;
import org.json.JSONObject;

public final class Stage156HostOptimizationChecks {
    private static int checks;
    private static void check(boolean value,String why){++checks;if(!value)throw new AssertionError(why);}

    private static final class TrackedStream extends InputStream {
        final byte[] bytes;
        int at,reads;
        TrackedStream(byte[] bytes){this.bytes=bytes;}
        @Override public int read(){++reads;return at<bytes.length?bytes[at++]&255:-1;}
        @Override public int read(byte[] output,int offset,int length){
            ++reads;
            if(at>=bytes.length)return-1;
            int count=Math.min(length,bytes.length-at);
            System.arraycopy(bytes,at,output,offset,count);at+=count;return count;
        }
    }

    @SuppressWarnings("unchecked")
    private static Map<Object,String[]> engineCache()throws Exception{
        Field field=EngineFeatures.class.getDeclaredField("CACHE");field.setAccessible(true);
        return (Map<Object,String[]>)field.get(null);
    }

    private static void manifest()throws Exception{
        Field names=PatchManifest.class.getDeclaredField("RESOURCE_NAME");names.setAccessible(true);
        Field digest=PatchManifest.class.getDeclaredField("SHA256");digest.setAccessible(true);
        check(names.get(null) instanceof Pattern&&digest.get(null) instanceof Pattern,"manifest patterns are not precompiled");
        JSONObject source=new JSONObject("{\"schema\":2,\"archives\":[\"patches/a.arc\"],"
            +"\"archive_encodings\":{\"patches/a.arc\":\"cp932\"},\"vm_encoding\":\"cp932\"}");
        JSONObject hashes=new JSONObject();
        for(int i=0;i<100;++i)hashes.put("script"+i+".mjo",String.format("%064x",i));
        source.put("resource_hashes",hashes);
        for(int i=0;i<20;++i)check(PatchManifest.parse(source.toString(),true).resourceHashes.size()==100,"manifest hash parsing");
        boolean rejected=false;
        try{PatchManifest.parse(source.toString().replace(String.format("%064x",0),"A"+String.format("%063x",0)),true);}
        catch(IllegalArgumentException expected){rejected=true;}
        check(rejected,"precompiled digest changed validation");
    }

    private static void engine()throws Exception{
        Map<Object,String[]> cache=engineCache();cache.clear();
        byte[] bytes="not an engine".getBytes("UTF-8");
        TrackedStream first=new TrackedStream(bytes);
        String[] empty=EngineFeatures.fromStream(first,"game/a.exe",bytes.length,1234);
        check(first.reads>0&&empty.length==0,"initial engine scan");
        String[] hit=EngineFeatures.fromStream(new InputStream(){
            @Override public int read(){throw new AssertionError("cache hit read the source");}
        },"game/a.exe",bytes.length,1234);
        check(hit.length==0&&hit!=empty,"metadata cache hit and defensive result copy");
        TrackedStream changed=new TrackedStream(bytes);
        EngineFeatures.fromStream(changed,"game/a.exe",bytes.length,1235);
        check(changed.reads>0,"mtime invalidation");
        TrackedStream other=new TrackedStream(bytes);
        EngineFeatures.fromStream(other,"game/b.exe",bytes.length,1235);
        check(other.reads>0,"same metadata cannot alias another source");
        TrackedStream mismatch=new TrackedStream(bytes);
        EngineFeatures.fromStream(mismatch,"game/mismatch.exe",bytes.length+1,1);
        TrackedStream mismatchAgain=new TrackedStream(bytes);
        EngineFeatures.fromStream(mismatchAgain,"game/mismatch.exe",bytes.length+1,1);
        check(mismatchAgain.reads>0,"stale declared size was cached");
        for(int i=0;i<40;++i)EngineFeatures.fromStream(new TrackedStream(bytes),"game/bound"+i,bytes.length,i+10);
        check(cache.size()<=32,"engine cache entry bound");
        EngineFeatures.EngineInput input=EngineFeatures.readStream(new TrackedStream(bytes));
        String[] one=input.features(),two=input.features();
        check(one!=two&&Arrays.equals(one,two),"EngineInput memo result contract");
    }

    private static void glyphs(){
        Object face=new Object(),other=new Object();
        GlyphCache cache=new GlyphCache(4,4096);
        int[] mask={2,1,10,20};
        cache.putGlyph(face,20,4,'A',mask);
        check(cache.getGlyph(face,20,4,'A')==mask,"glyph cache hit");
        check(cache.getGlyph(other,20,4,'A')==null&&cache.getGlyph(face,21,4,'A')==null
            &&cache.getGlyph(face,20,1,'A')==null&&cache.getGlyph(face,20,4,'B')==null,"glyph key isolation");
        int[] line=GlyphCache.composeLine(2,1,1,new int[]{0,1},new int[]{0,0},
            new int[][]{{1,1,128},{1,1,64}});
        check(Arrays.equals(line,new int[]{2,1,128,64}),"whole-line mask composition");
        int[] overlap=GlyphCache.composeLine(1,1,1,new int[]{0,0},new int[]{0,0},
            new int[][]{{1,1,64},{1,1,128}});
        check(overlap[2]==160,"source-over composition");
        int[] sampled=GlyphCache.composeLine(1,1,2,new int[]{0},new int[]{0},
            new int[][]{{2,2,0,64,128,255}});
        check(sampled[2]==112,"single final downsampling pass");
        cache.put(face,"legacy",new int[]{1,1,7});
        check(cache.get(face,"legacy")!=null,"legacy line API retained");
        for(int i=0;i<20;++i)cache.putGlyph(face,20,4,1000+i,new int[]{1,1,i});
        check(cache.size()<=4&&cache.bytes()<=4096,"shared line/glyph LRU bounds");
        GlyphCache legacy=new GlyphCache(2,36);
        int[] pixels={1,2,3};Object one=new Object();
        legacy.put(one,"a",pixels);legacy.put(one,"b",pixels);
        check(legacy.bytes()==28&&legacy.size()==2,"legacy byte accounting");
        legacy.get(one,"a");legacy.put(one,"c",pixels);
        check(legacy.get(one,"b")==null&&legacy.get(one,"a")==pixels,"legacy LRU behavior");
    }

    private static void saveChunks(File root)throws Exception{
        Files.createDirectories(root.toPath());
        byte[] raw=new byte[56000];Arrays.fill(raw,(byte)'7');
        File file=new File(root,"object.mjb");
        SaveChunkIO.replace(file,SaveChunkIO.encode(raw));
        check(Arrays.equals(raw,SaveChunkIO.read(file)),"atomic chunk replacement");
        check(!new File(file.getPath()+".writing").exists(),"temporary chunk cleanup");
    }

    public static void main(String[] args)throws Exception{
        manifest();engine();glyphs();saveChunks(new File(args[0]));
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"engine_cache_limit\":32}");
    }
}
