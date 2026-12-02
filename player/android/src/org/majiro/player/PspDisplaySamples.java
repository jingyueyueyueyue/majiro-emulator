package org.majiro.player;

/** Atomic actual-display samples. No polling, elapsed-time or FPS synthesis. */
final class PspDisplaySamples {
    private boolean active,ready;
    private int epoch,vcount;
    private long timestampNanos=-1;
    synchronized int active(boolean value) {
        if(active==value)return epoch;
        active=value;ready=false;timestampNanos=-1;++epoch;
        return epoch;
    }
    synchronized boolean active(int epoch){return active&&this.epoch==epoch;}
    synchronized void callback(int epoch,long frameTimeNanos) {
        if(!active(epoch)||frameTimeNanos<=0||frameTimeNanos<=timestampNanos)return;
        timestampNanos=frameTimeNanos;++vcount;ready=true;
    }
    synchronized int[] snapshot() {
        long microseconds=ready?timestampNanos/1000:0;
        return new int[]{ready?1:0,vcount,(int)microseconds,(int)(microseconds>>>32),epoch};
    }
}
