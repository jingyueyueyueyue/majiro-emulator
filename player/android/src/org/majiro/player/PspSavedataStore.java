package org.majiro.player;

import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.UUID;
import java.util.regex.Pattern;
import org.json.JSONArray;
import org.json.JSONObject;
import android.system.Os;
import android.system.OsConstants;

/** All logical save partitions in one target namespace, with snapshot tokens. */
final class PspSavedataStore {
    private final File games,current;
    private final Map<String,String> titles;
    private final HashMap<String,Entry> entries=new HashMap<>();
    // A catalog can span many games. Retain at most 1 MiB of verified index bytes.
    private static final int MAX_CACHED_INDEXES=16;
    private static final int MAX_CACHED_INDEX_BYTES=64*1024;
    private final Map<String,byte[]> indexBytes=new LinkedHashMap<String,byte[]>(16,0.75f,true){
        @Override protected boolean removeEldestEntry(Map.Entry<String,byte[]> eldest){
            return size()>MAX_CACHED_INDEXES;
        }
    };
    private long generation;
    private static final Pattern GAME_ROOT=Pattern.compile("[0-9a-f]{24}");
    private static final Pattern INDEX=Pattern.compile("index(?:_[0-9a-f]{64})?\\.mjs");
    private static final Pattern OBJECT=Pattern.compile("(?:[0-9a-f]{64}\\.mjb|thumb_[A-Za-z0-9_-]{1,100}\\.png)");
    private static final class Entry {
        final File root,index;final String digest;
        Entry(File root,File index,String digest){this.root=root;this.index=index;this.digest=digest;}
    }
    PspSavedataStore(File games,File current,Map<String,String> titles)throws Exception{
        this.games=games.getCanonicalFile();this.current=current.getCanonicalFile();this.titles=new HashMap<>(titles);
        if(!this.games.isDirectory())throw new IOException("target save namespace is unavailable");
    }
    private void rememberIndex(String digest,byte[] data){
        if(data.length<=MAX_CACHED_INDEX_BYTES)indexBytes.put(digest,data);
    }
    private static byte[] read(File file)throws Exception{
        if(!file.isFile()||file.length()>32L*1024*1024)throw new IOException("save file missing or oversized");
        return file.getName().endsWith(".mjb") ? SaveChunkIO.read(file) : Files.readAllBytes(file.toPath());
    }
    private static File child(File root,String name)throws Exception{
        File path=new File(root,name).getCanonicalFile();
        if(!path.getParentFile().equals(root))throw new IOException("save file escaped its root");return path;
    }
    private static File[] indexes(File root)throws Exception{
        File[] list=root.listFiles(file->file.isFile()&&INDEX.matcher(file.getName()).matches());
        if(list==null)throw new IOException("cannot enumerate target save directory");
        Arrays.sort(list,(a,b)->a.getName().compareTo(b.getName()));
        if(list.length>256)throw new IOException("too many target save partitions");return list;
    }
    private static void sync(File directory)throws Exception{
        FileDescriptor fd=Os.open(directory.getAbsolutePath(),OsConstants.O_RDONLY,0);
        try{Os.fsync(fd);}finally{Os.close(fd);}
    }
    synchronized String catalog()throws Exception{
        entries.clear();indexBytes.clear();generation++;
        JSONArray result=new JSONArray();
        File[] roots=games.listFiles(file->file.isDirectory()&&GAME_ROOT.matcher(file.getName()).matches());
        if(roots==null)throw new IOException("cannot enumerate target namespace");
        Arrays.sort(roots,(a,b)->a.getName().compareTo(b.getName()));
        if(roots.length>512)throw new IOException("too many target game roots");
        for(File candidate:roots){
            File base=candidate.getCanonicalFile();
            if(!base.getParentFile().equals(games))throw new IOException("game save root escaped namespace");
            for(int variant=0;variant<2;variant++){
                File root=variant==0?base:child(base,"original");
                if(!root.isDirectory())continue;
                for(File file:indexes(root)){
                    File index=child(root,file.getName());
                    byte[] data=read(index);
                    String digest=SaveChunkIO.sha256(data);
                    // The caller consumes rows in catalog order. Seed the first batch.
                    if(indexBytes.size()<MAX_CACHED_INDEXES)rememberIndex(digest,data);
                    String token=generation+"-"+entries.size();entries.put(token,new Entry(root,index,digest));
                    result.put(new JSONObject().put("id",token).put("game",base.getName())
                        .put("title",titles.containsKey(base.getName())?titles.get(base.getName()):base.getName())
                        .put("variant",variant==0?"local":"original").put("root",root.getAbsolutePath())
                        .put("index",index.getName()).put("fingerprint",digest)
                        .put("modified",index.lastModified()).put("current_root",root.equals(current)));
                }
            }
        }
        return new JSONObject().put("schema",1).put("scope","target-namespace-all-partitions")
            .put("generation",generation).put("entries",result).toString();
    }
    private Entry entry(String token)throws IOException{
        Entry entry=entries.get(token);
        if(entry==null)throw new IOException("stale savedata list token");
        return entry;
    }
    private byte[] checkedIndex(Entry entry)throws Exception{
        if(!entry.index.isFile())throw new IOException("savedata changed after list snapshot");
        // Always read the live file. A replacement can preserve its size and timestamp.
        byte[] data=read(entry.index);
        byte[] snapshot=indexBytes.get(entry.digest);
        boolean matches=snapshot!=null ? Arrays.equals(snapshot,data) : SaveChunkIO.sha256(data).equals(entry.digest);
        if(!matches)throw new IOException("savedata changed after list snapshot");
        if(snapshot==null)rememberIndex(entry.digest,data);
        return data;
    }
    synchronized String read(String token,String name)throws Exception{
        Entry entry=entry(token);
        byte[] index=checkedIndex(entry);
        if(!INDEX.matcher(name).matches()&&!OBJECT.matcher(name).matches())
            throw new IOException("invalid target save filename");
        File file=child(entry.root,name);
        return new String(file.equals(entry.index) ? index : read(file),StandardCharsets.UTF_8);
    }
    synchronized String delete(String encoded)throws Exception{
        JSONObject request=new JSONObject(encoded);Entry selected=entry(request.getString("id"));
        checkedIndex(selected);
        if(!selected.digest.equals(request.getString("fingerprint")))throw new IOException("savedata fingerprint mismatch");
        HashMap<String,String> expected=new HashMap<>();JSONArray snapshots=request.getJSONArray("indexes");
        for(int n=0;n<snapshots.length();n++){
            JSONObject row=snapshots.getJSONObject(n);String name=row.getString("name");
            if(!INDEX.matcher(name).matches()||expected.put(name,row.getString("fingerprint"))!=null)
                throw new IOException("invalid savedata partition snapshot");
        }
        File[] existing=indexes(selected.root);
        if(existing.length!=expected.size())throw new IOException("save partitions changed after snapshot");
        for(File index:existing){
            String name=index.getName();
            if(!SaveChunkIO.sha256(read(child(selected.root,name))).equals(expected.get(name)))
                throw new IOException("save partition changed after snapshot");
        }
        ArrayList<File> garbage=new ArrayList<>();JSONArray collect=request.getJSONArray("collect");
        for(int n=0;n<collect.length();n++){
            String name=collect.getString(n);
            if(!OBJECT.matcher(name).matches())throw new IOException("invalid unused save object");
            garbage.add(child(selected.root,name));
        }
        File tomb=child(selected.root,"psp-delete-"+UUID.randomUUID()+".retired");
        boolean removed=false;String error="";long bytes=0;
        try{
            Os.rename(selected.index.getAbsolutePath(),tomb.getAbsolutePath());
            try{sync(selected.root);removed=true;}
            catch(Exception publication){
                try{Os.rename(tomb.getAbsolutePath(),selected.index.getAbsolutePath());sync(selected.root);}
                catch(Exception rollback){removed=!selected.index.exists();}
                throw publication;
            }
            bytes+=tomb.length();if(!tomb.delete())throw new IOException("retired index cleanup failed");
            for(File object:garbage)if(object.exists()){
                long length=object.length();if(!object.delete())throw new IOException("unused save object cleanup failed");bytes+=length;
            }
            sync(selected.root);
        }catch(Exception failure){error=failure.toString();}
        // Every entry token is consumed, including errors; caller must refresh.
        entries.clear();indexBytes.clear();
        return new JSONObject().put("removed",removed).put("error",error).put("bytes",bytes)
            .put("current_root",selected.root.equals(current)).put("index",selected.index.getName()).toString();
    }
}
