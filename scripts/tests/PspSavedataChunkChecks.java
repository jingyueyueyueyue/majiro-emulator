package org.majiro.player;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.attribute.FileTime;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import java.util.Locale;
import org.json.JSONArray;
import org.json.JSONObject;

public final class PspSavedataChunkChecks {
    private interface Request { void run()throws Exception; }
    private static void reject(String reason,Request request)throws Exception{
        try{request.run();}
        catch(IOException expected){
            if(!reason.equals(expected.getMessage()))throw expected;
            return;
        }
        throw new AssertionError("accepted request: "+reason);
    }
    private static void flipByte(Path path)throws Exception{
        FileTime modified=Files.getLastModifiedTime(path);
        byte[] data=Files.readAllBytes(path);
        data[0]^=1;
        SaveChunkIO.replace(path.toFile(),data);
        Files.setLastModifiedTime(path,modified);
    }
    private static void checkSnapshots(PspSavedataStore store,Path root,String oldToken,String object)throws Exception{
        Path index=root.resolve("index.mjs");
        String sibling="index_"+String.join("",Collections.nCopies(64,"c"))+".mjs";
        Files.write(root.resolve(sibling),"abc".getBytes(StandardCharsets.UTF_8));
        JSONArray rows=new JSONObject(store.catalog()).getJSONArray("entries");
        JSONObject selected=rows.getJSONObject(0);
        String token=selected.getString("id");
        reject("stale savedata list token",()->store.read(oldToken,object));
        JSONArray indexes=new JSONArray();
        String siblingDigest=null;
        for(int i=0;i<rows.length();i++){
            JSONObject row=rows.getJSONObject(i);
            String name=row.getString("index"),digest=row.getString("fingerprint");
            indexes.put(new JSONObject().put("name",name).put("fingerprint",digest));
            if(name.equals(sibling))siblingDigest=digest;
        }
        if(!"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad".equals(siblingDigest)
                ||!store.read(token,sibling).equals("abc"))
            throw new AssertionError("partition fingerprint or sibling index read changed");

        JSONObject deletion=new JSONObject().put("id",token).put("indexes",indexes)
            .put("collect",new JSONArray().put(object)).put("fingerprint",siblingDigest);
        reject("savedata fingerprint mismatch",()->store.delete(deletion.toString()));
        deletion.put("fingerprint",selected.getString("fingerprint"));
        flipByte(index);
        String changed="savedata changed after list snapshot";
        reject(changed,()->store.read(token,"index.mjs"));
        reject(changed,()->store.read(token,object));
        reject(changed,()->store.delete(deletion.toString()));
        flipByte(index);
        flipByte(root.resolve(sibling));
        reject("save partition changed after snapshot",()->store.delete(deletion.toString()));
        if(!Files.exists(root.resolve(object))||!store.read(token,"index.mjs").equals("published index"))
            throw new AssertionError("rejected deletion changed published data");
    }
    private static void checkFallbacks(PspSavedataStore store,Path root,String object)throws Exception{
        // Exceed both the retained row count and the individual snapshot size.
        for(int i=0;i<17;i++)
            Files.write(root.resolve(String.format(Locale.ROOT,"index_%064x.mjs",i)),new byte[]{(byte)i});
        String large="index_"+String.join("",Collections.nCopies(64,"f"))+".mjs";
        byte[] data=new byte[65537];
        Arrays.fill(data,(byte)'x');
        Files.write(root.resolve(large),data);
        JSONArray rows=new JSONObject(store.catalog()).getJSONArray("entries");
        for(int i=0;i<rows.length();i++){
            JSONObject row=rows.getJSONObject(i);
            String name=row.getString("index");
            String content=store.read(row.getString("id"),name);
            if(!content.equals(new String(Files.readAllBytes(root.resolve(name)),StandardCharsets.UTF_8)))
                throw new AssertionError("wrong partition bytes: "+name);
        }
        String first=rows.getJSONObject(0).getString("id");
        String last=rows.getJSONObject(rows.length()-1).getString("id");
        flipByte(root.resolve("index.mjs"));
        flipByte(root.resolve(large));
        reject("savedata changed after list snapshot",()->store.read(first,object));
        reject("savedata changed after list snapshot",()->store.read(last,large));
    }
    public static void main(String[] args)throws Exception {
        Path games=new java.io.File(args[0]).toPath();Path root=games.resolve("aaaaaaaaaaaaaaaaaaaaaaaa");
        Files.createDirectories(root);Files.write(root.resolve("index.mjs"),"published index".getBytes(StandardCharsets.UTF_8));
        byte[] raw=new byte[56000];Arrays.fill(raw,(byte)'2');String name=String.join("",Collections.nCopies(64,"b"))+".mjb";
        Files.write(root.resolve(name),raw);
        PspSavedataStore store=new PspSavedataStore(games.toFile(),root.toFile(),Collections.emptyMap());
        String token=new JSONObject(store.catalog()).getJSONArray("entries").getJSONObject(0).getString("id");
        String before=store.read(token,name);SaveChunkIO.replace(root.resolve(name).toFile(),SaveChunkIO.encode(raw));
        if(!before.equals(store.read(token,name))||before.length()!=56000)throw new AssertionError("PSP compressed savedata read changed");
        if(!store.read(token,"index.mjs").equals("published index"))throw new AssertionError("PSP index read changed");
        checkSnapshots(store,root,token,name);
        checkFallbacks(store,root,name);
        System.out.println("PASS: PSP chunk reads, fingerprints, stale tokens, deletion guards and cache fallbacks");
    }
}
