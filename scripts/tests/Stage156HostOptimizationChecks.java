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

    private static GlyphCache.Key key(Object face, String text) {
        return new GlyphCache.Key(face, false, 20, 4, new int[]{10}, text, false);
    }

    private static void glyphs(){
        Object face=new Object();
        GlyphCache cache=new GlyphCache(2,36);
        int[] steps={10};
        GlyphCache.Key first=new GlyphCache.Key(face,false,20,4,steps,"a",false);
        byte[] mask=GlyphScratch.mask(2,1);
        GlyphScratch.downsample(new byte[]{10,(byte)255,99},3,2,1,1,mask);
        check(Arrays.equals(GlyphScratch.expand(mask),new int[]{2,1,10,255}),"unsigned mask plus row padding");
        cache.put(first,mask);
        steps[0]=11;
        check(cache.get(key(face,"a"))==mask,"cached advances belong to the cache");
        check(cache.get(key(new Object(),"a"))==null,"typeface isolation");
        check(cache.get(new GlyphCache.Key(face,true,20,4,new int[]{10},"a",false))==null,"locale isolation");
        check(cache.get(new GlyphCache.Key(face,false,21,4,new int[]{10},"a",false))==null,"height isolation");
        check(cache.get(new GlyphCache.Key(face,false,20,1,new int[]{10},"a",false))==null,"quality isolation");
        check(cache.get(new GlyphCache.Key(face,false,20,4,steps,"a",false))==null,"advance isolation");
        cache.put(key(face,"b"),mask);
        check(cache.bytes()==32&&cache.size()==2,"mask and layout memory accounting");
        cache.get(first);cache.put(key(face,"c"),mask);
        check(cache.get(key(face,"b"))==null&&cache.get(first)==mask,"LRU eviction");
        cache.put(first,GlyphScratch.mask(10,1));
        check(cache.size()==1&&cache.bytes()==24,"replacement budget");
        cache.put(key(face,"d"),new byte[100]);
        check(cache.size()==1&&cache.bytes()==24,"oversized line evicted a useful mask");
        byte[] sampled=GlyphScratch.mask(1,1);
        GlyphScratch.downsample(new byte[]{0,64,0,0,(byte)128,(byte)255,0,0},4,1,1,2,sampled);
        check(GlyphScratch.expand(sampled)[2]==112,"single final downsampling pass");
        cache.clear();check(cache.bytes()==0&&cache.size()==0,"cache reset");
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
