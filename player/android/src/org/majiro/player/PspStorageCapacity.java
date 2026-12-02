package org.majiro.player;

import android.os.StatFs;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;

/** Real target allocation receipt; this is not a PSP firmware size formula. */
public final class PspStorageCapacity {
    private PspStorageCapacity() {}
    private static void syncDirectory(File path) throws Exception {
        if(!path.isDirectory())throw new IOException("allocation sync target is not a directory");
        FileDescriptor fd=Os.open(path.getAbsolutePath(),OsConstants.O_RDONLY,0);
        try { Os.fsync(fd); } finally { Os.close(fd); }
    }
    public static String request(File gameFiles,String request) throws Exception {
        String[] rows=request.split("\\n",-1);
        if(rows.length<2||!rows[0].equals("psp_allocation_probe"))
            throw new IllegalArgumentException("invalid PSP allocation request");
        long[] sizes=new long[rows.length-1];long total=0;
        for(int i=1;i<rows.length;i++){
            if(!rows[i].matches("[1-9][0-9]{0,7}"))throw new IllegalArgumentException("invalid allocation length");
            sizes[i-1]=Long.parseLong(rows[i]);total+=sizes[i-1];
        }
        if(sizes.length>1024||total>32L*1024*1024)throw new IllegalArgumentException("allocation plan bound");
        return probe(gameFiles,sizes);
    }
    static synchronized String probe(File gameFiles,long[] sizes) throws Exception {
        if(gameFiles==null||!gameFiles.isDirectory())throw new IOException("save directory is unavailable");
        StatFs geometry=new StatFs(gameFiles.getAbsolutePath());
        long unit=geometry.getBlockSizeLong(),available=geometry.getAvailableBlocksLong(),required=0;
        if(unit<=0||available<0)throw new IOException("invalid target allocation geometry");
        for(long size:sizes)required+=1+(size-1)/unit;
        // One directory block is reserved for the isolated probe and target
        // metadata growth. Existing target chunks are never credited/deduped.
        required+=1;
        if(available<required)return "OK insufficient "+unit+" "+available+" "+required+" 0";
        File probe=File.createTempFile("psp-allocation-",".probe",gameFiles);
        ArrayList<File> files=new ArrayList<>();long allocated=0;boolean noSpace=false;long failureAvailable=available;
        Exception failure=null;
        try {
            if(!probe.delete()||!probe.mkdir())throw new IOException("cannot create isolated allocation probe");
            syncDirectory(gameFiles);
            byte[] block=new byte[16384];int random=0x6D2B79F5;
            for(int n=0;n<sizes.length;n++){
                File part=new File(probe,"part_"+n+".tmp");files.add(part);
                try(FileOutputStream output=new FileOutputStream(part)){
                    long left=sizes[n];
                    while(left>0){
                        int count=(int)Math.min(left,block.length);
                        for(int j=0;j<count;j++){random^=random<<13;random^=random>>>17;random^=random<<5;block[j]=(byte)random;}
                        output.write(block,0,count);left-=count;
                    }
                    output.getFD().sync();
                }
                long bytes=Os.stat(part.getAbsolutePath()).st_blocks*512L;
                if(bytes<sizes[n])throw new IOException("allocation probe is sparse or compressed");
                allocated+=1+(bytes-1)/unit;
            }
            syncDirectory(probe);
            long directoryBytes=Os.stat(probe.getAbsolutePath()).st_blocks*512L;
            allocated+=Math.max(1,(directoryBytes+unit-1)/unit);
            if(allocated>required)required=allocated;
        } catch(Exception error){
            Throwable cause=error;
            while(cause!=null){
                if(cause instanceof ErrnoException&&((ErrnoException)cause).errno==OsConstants.ENOSPC){
                    noSpace=true;failureAvailable=new StatFs(gameFiles.getAbsolutePath()).getAvailableBlocksLong();break;
                }
                cause=cause.getCause();
            }
            if(!noSpace)failure=error;
        } finally {
            for(File part:files)if(part.exists()&&!part.delete())failure=new IOException("probe file cleanup failed");
            if(probe.exists()&&!probe.delete())failure=new IOException("probe directory cleanup failed");
            try{syncDirectory(gameFiles);}catch(Exception error){failure=error;}
        }
        if(failure!=null)throw failure;
        if(noSpace)return "OK insufficient "+unit+" "+failureAvailable+" "+required+" "+allocated;
        return "OK allocated "+unit+" "+available+" "+required+" "+allocated;
    }
}
