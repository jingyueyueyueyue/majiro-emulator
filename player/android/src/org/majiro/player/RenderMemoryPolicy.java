package org.majiro.player;

/** Bounded in-memory caches; no disk cache or device-specific CPU assumptions. */
final class RenderMemoryPolicy {
    static final long MIB=1024L*1024;
    private RenderMemoryPolicy(){}

    static long imageBytes(long totalBytes,long availableBytes,int heapMiB,
                           boolean lowMemory,int width,int height){
        if(lowMemory||heapMiB<192||totalBytes<4_000_000_000L||availableBytes<512*MIB)
            return 64*MIB;
        long pixels=(long)Math.max(0,width)*Math.max(0,height);
        long target=64*MIB;
        if(pixels>=960L*544&&totalBytes>=5_500_000_000L)target=192*MIB;
        if(pixels>=1920L*1080&&totalBytes>=7_500_000_000L)target=256*MIB;
        // Keep ample headroom for decode buffers, movie frames and native pages.
        return Math.max(64*MIB,Math.min(target,availableBytes/8));
    }

    static int glyphEntries(long totalBytes,int heapMiB,boolean lowMemory){
        if(lowMemory||heapMiB<192||totalBytes<4_000_000_000L)return 32;
        return totalBytes>=7_500_000_000L&&heapMiB>=384?512:256;
    }

    static long glyphBytes(long totalBytes,int heapMiB,boolean lowMemory){
        int entries=glyphEntries(totalBytes,heapMiB,lowMemory);
        return (entries==32?8:entries==256?24:32)*MIB;
    }
}
