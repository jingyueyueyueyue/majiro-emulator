package org.majiro.player;

import android.os.StatFs;
import android.system.Os;
import java.io.File;
import java.nio.file.Files;

public final class PspStorageCapacityChecks {
    static int checks;
    static void check(boolean value){checks++;if(!value)throw new AssertionError("capacity check "+checks);}
    public static void main(String[] args)throws Exception{
        File root=new File(args[0]);root.mkdirs();
        File committed=new File(root,"index.mjs");Files.write(committed.toPath(),new byte[]{7,8,9});
        String result=PspStorageCapacity.request(root,"psp_allocation_probe\n56000\n3000");
        check(result.equals("OK allocated 4096 100000 16 16"));
        check(root.listFiles().length==1&&Files.readAllBytes(committed.toPath())[0]==7);
        check(Os.writtenFiles==2&&Os.synced>=3&&Os.nonzeroBytes>0);
        StatFs.available=2;
        check(PspStorageCapacity.request(root,"psp_allocation_probe\n56000\n3000").equals("OK insufficient 4096 2 16 0"));
        check(root.listFiles().length==1);StatFs.available=100000;
        Os.noSpace=true;
        check(PspStorageCapacity.request(root,"psp_allocation_probe\n56000").equals("OK insufficient 4096 0 15 0"));
        check(root.listFiles().length==1);StatFs.available=100000;
        Os.failSync=true;
        try{PspStorageCapacity.request(root,"psp_allocation_probe\n56000");throw new AssertionError("sync failure accepted");}
        catch(android.system.ErrnoException expected){check(root.listFiles().length==1);}
        Os.failSync=false;Os.sparse=true;
        try{PspStorageCapacity.request(root,"psp_allocation_probe\n56000");throw new AssertionError("sparse accepted");}
        catch(java.io.IOException expected){check(expected.getMessage().contains("sparse"));}
        check(root.listFiles().length==1);Os.sparse=false;
        for(String invalid:new String[]{"psp_allocation_probe\n0","psp_allocation_probe\n-1","psp_allocation_probe\n1\n","psp_allocation_probe\n99999999"}){
            try{PspStorageCapacity.request(root,invalid);throw new AssertionError("invalid plan accepted");}
            catch(IllegalArgumentException expected){check(root.listFiles().length==1);}
        }
        System.out.println("{\"checks\":"+checks+",\"status\":\"passed\"}");
    }
}
