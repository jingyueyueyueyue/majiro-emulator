package org.majiro.player;

import java.io.File;
import java.io.IOException;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.Iterator;
import java.util.HashSet;
import java.util.regex.Pattern;

/** Bounded enumeration of ONE app-owned save directory. Lua validates reachability. */
final class SaveObjectCatalog {
    private static final Pattern INDEX=Pattern.compile("index(?:_[0-9a-f]{64})?\\.mjs");
    private static final Pattern CHUNK=Pattern.compile("[0-9a-f]{64}\\.mjb");
    private static final Pattern OBJECT=Pattern.compile("(?:"+CHUNK+"|thumb_[0-9a-f]{64}\\.png)");
    private static final Pattern PENDING=Pattern.compile("(?:"+OBJECT+"|"+INDEX+")\\.writing");
    private final Path root;
    private final HashMap<String,String> indexes=new HashMap<>();
    private final HashSet<String> listed=new HashSet<>();
    private DirectoryStream<Path> directory;
    private Iterator<Path> iterator;
    private long generation;
    private String token;
    private boolean discovering;
    private long started;

    SaveObjectCatalog(File folder)throws IOException { root=folder.getCanonicalFile().toPath(); }

    private static String stamp(Path file)throws IOException {
        if(!Files.isRegularFile(file,LinkOption.NOFOLLOW_LINKS))throw new IOException("save index is not a regular file");
        return Files.size(file)+":"+Files.getLastModifiedTime(file,LinkOption.NOFOLLOW_LINKS).toString();
    }
    synchronized void close()throws IOException {
        token=null;iterator=null;
        if(directory!=null){try{directory.close();}finally{directory=null;}}
    }
    synchronized String begin()throws IOException {
        close();indexes.clear();listed.clear();discovering=true;
        started=System.currentTimeMillis();
        directory=Files.newDirectoryStream(root);iterator=directory.iterator();
        token=Long.toString(++generation);
        return "OK "+token;
    }
    synchronized String indexes(String requested)throws IOException {
        if(token==null||!token.equals(requested)||!discovering)throw new IOException("stale index discovery");
        StringBuilder reply=new StringBuilder();int examined=0;long deadline=System.nanoTime()+2_000_000L;
        while(examined<128&&System.nanoTime()<deadline&&iterator.hasNext()){
            Path file=iterator.next();examined++;String name=file.getFileName().toString();
            if(name.startsWith("index")&&name.endsWith(".mjs")){
                if(!INDEX.matcher(name).matches())throw new IOException("unknown save index format");
                indexes.put(name,stamp(file));
                if(indexes.size()>256)throw new IOException("too many save indexes");
                if(listed.add(name))reply.append(name).append('\n');
            }
        }
        boolean done=!iterator.hasNext();
        if(done){
            // Include indexes published by the owner during this enumeration.
            ArrayList<String> names=new ArrayList<>(indexes.keySet());Collections.sort(names);
            for(String name:names)if(listed.add(name))reply.append(name).append('\n');
            directory.close();directory=null;iterator=null;discovering=false;
        }
        return "OK "+(done?"done":"more")+"\n"+reply;
    }
    private void verify(String requested)throws IOException {
        if(token==null||!token.equals(requested))throw new IOException("stale save maintenance token");
        if(discovering)throw new IOException("save index discovery incomplete");
        for(String name:indexes.keySet())if(!indexes.get(name).equals(stamp(root.resolve(name)))){
            close();throw new IOException("save indexes changed outside the owner");
        }
    }
    /** Called only after the owner has published/deleted an index on the VM thread. */
    synchronized void changed(String name)throws IOException {
        if(token==null||!INDEX.matcher(name).matches())return;
        Path file=root.resolve(name);
        if(Files.exists(file,LinkOption.NOFOLLOW_LINKS)){
            if(!indexes.containsKey(name)&&!discovering){close();return;}
            indexes.put(name,stamp(file));
        }else close();
    }
    synchronized String check(String requested)throws IOException { verify(requested);return "OK"; }
    synchronized String next(String requested)throws IOException {
        verify(requested);
        if(directory==null){directory=Files.newDirectoryStream(root);iterator=directory.iterator();}
        StringBuilder reply=new StringBuilder();int examined=0;
        long deadline=System.nanoTime()+2_000_000L;
        while(examined<128&&System.nanoTime()<deadline&&iterator.hasNext()){
            Path file=iterator.next();examined++;
            String name=file.getFileName().toString();
            if(name.startsWith("index")&&name.endsWith(".mjs")&&!indexes.containsKey(name)){
                close();throw new IOException("unexpected save index during sweep");
            }
            if((OBJECT.matcher(name).matches()||stalePending(file,name))&&Files.isRegularFile(file,LinkOption.NOFOLLOW_LINKS))reply.append(name).append('\n');
        }
        boolean done=!iterator.hasNext();
        if(done){directory.close();directory=null;iterator=null;}
        return "OK "+(done?"done":"more")+"\n"+reply;
    }
    synchronized String delete(String requested,String body)throws IOException {
        verify(requested);long bytes=0;int count=0,entries=0;
        String[] names=body.split("\n");
        for(String name:names){
            if(name.isEmpty())continue;
            if(++entries>128||!(OBJECT.matcher(name).matches()||stalePending(root.resolve(name),name)))throw new IOException("invalid save maintenance deletion");
        }
        for(String name:names){
            if(name.isEmpty())continue;
            Path file=root.resolve(name);
            if(!Files.isRegularFile(file,LinkOption.NOFOLLOW_LINKS))continue;
            long length=Files.size(file);
            if(Files.deleteIfExists(file)){bytes+=length;count++;}
        }
        return "OK "+count+" "+bytes;
    }
    private boolean stalePending(Path file,String name)throws IOException {
        if(!PENDING.matcher(name).matches()||!Files.isRegularFile(file,LinkOption.NOFOLLOW_LINKS)
            ||Files.getLastModifiedTime(file,LinkOption.NOFOLLOW_LINKS).toMillis()>=started)return false;
        String base=name.substring(0,name.length()-8);
        return !INDEX.matcher(base).matches()||indexes.containsKey(base);
    }
    synchronized String pack(String requested,String name)throws Exception {
        verify(requested);
        if(!CHUNK.matcher(name).matches())throw new IOException("invalid save compaction object");
        Path file=root.resolve(name);
        if(!Files.isRegularFile(file,LinkOption.NOFOLLOW_LINKS))throw new IOException("compaction object missing");
        return "OK "+SaveChunkIO.compact(file.toFile(),true);
    }
}
