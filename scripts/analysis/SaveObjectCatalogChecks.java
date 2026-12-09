package org.majiro.player;
import java.io.File;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;

public final class SaveObjectCatalogChecks {
    static void check(boolean value,String why){if(!value)throw new AssertionError(why);}
    static void write(Path path,String text)throws Exception{Files.write(path,text.getBytes(StandardCharsets.UTF_8));}
    static String discover(SaveObjectCatalog store)throws Exception{
        String token=store.begin().substring(3);int count=0;
        while(true){String reply=store.indexes(token);count++;if(reply.startsWith("OK done\n"))break;check(count<10000,"enumeration stalled");}
        return token;
    }
    public static void main(String[] args)throws Exception{
        Path root=new File(args[0]).toPath();Files.createDirectories(root);
        Path index=root.resolve("index.mjs");write(index,"published");
        String blob=new String(new char[64]).replace('\0','a')+".mjb";
        write(root.resolve(blob),"unused payload");write(root.resolve(blob+".writing"),"unfinished");
        write(root.resolve("userdata.txt"),"keep custom data");
        for(int i=0;i<1000;i++)write(root.resolve("unrelated_"+i),"x");
        SaveObjectCatalog store=new SaveObjectCatalog(root.toFile());String token=discover(store);
        int pages=0,seen=0;
        while(true){String reply=store.next(token);pages++;if(reply.contains(blob+"\n"))seen++;if(reply.startsWith("OK done\n"))break;}
        check(pages>=8&&seen==1,"bounded enumeration or name filtering failed");
        check(store.delete(token,blob).equals("OK 1 14"),"wrong cleanup receipt");
        check(Files.exists(root.resolve(blob+".writing"))&&Files.exists(root.resolve("userdata.txt")),"non-object deleted");
        for(String invalid:new String[]{"../index.mjs","index.mjs","userdata.txt"}){
            try{store.delete(token,invalid);throw new AssertionError("unsafe deletion accepted");}catch(java.io.IOException expected){}
        }
        check(store.delete(token,blob+".writing").startsWith("OK 1 "),"stale atomic write not cleaned");
        Path fresh=root.resolve(blob+".writing");write(fresh,"active");
        Files.setLastModifiedTime(fresh,java.nio.file.attribute.FileTime.fromMillis(System.currentTimeMillis()+60000));
        try{store.delete(token,blob+".writing");throw new AssertionError("fresh write deleted");}catch(java.io.IOException expected){}
        write(index,"owner update");store.changed("index.mjs");check(store.check(token).equals("OK"),"owner update rejected");
        write(index,"unexpected external update with different length");
        try{store.delete(token,blob);throw new AssertionError("changed index ignored");}catch(java.io.IOException expected){}
        token=discover(store);Path foreign=root.resolve("index_"+new String(new char[64]).replace('\0','b')+".mjs");
        write(foreign,"new partition");store.changed(foreign.getFileName().toString());
        try{store.check(token);throw new AssertionError("new partition ignored");}catch(java.io.IOException expected){}
        // Discovery can overlap the first owner publication of a partition.
        token=store.begin().substring(3);Path another=root.resolve("index_"+new String(new char[64]).replace('\0','c')+".mjs");
        write(another,"new during discovery");store.changed(another.getFileName().toString());
        String names="";while(true){String reply=store.indexes(token);names+=reply;if(reply.startsWith("OK done\n"))break;}
        check(names.contains(another.getFileName().toString()),"new discovery index lost");store.check(token);store.close();
        write(root.resolve("index_future.mjs"),"future format");
        try{discover(store);throw new AssertionError("unknown index ignored");}catch(java.io.IOException expected){store.close();}
        System.out.println("PASS: bounded discovery/sweep, owner publication, mutation fencing, strict deletion and custom/temp preservation");
    }
}
