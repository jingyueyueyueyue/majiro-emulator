package org.majiro.player;

import android.os.Handler;
import android.os.Looper;
import android.view.Choreographer;

/** Target display callback clock. Its vcount is not a calibrated PSP VBlank. */
public final class PspDisplayClock {
    private static final PspDisplaySamples samples=new PspDisplaySamples();
    private static final Handler main=new Handler(Looper.getMainLooper());
    // Access only on Android's main looper.
    private static Choreographer.FrameCallback callback;
    private static int scheduledEpoch;
    private PspDisplayClock(){}
    public static void active(final boolean value) {
        final int epoch=samples.active(value);
        Runnable change=new Runnable(){@Override public void run(){
            // A delayed resume must not restart callbacks after a later pause.
            if(samples.snapshot()[4]!=epoch)return;
            if(callback!=null){Choreographer.getInstance().removeFrameCallback(callback);callback=null;}
            if(!samples.active(epoch))return;
            scheduledEpoch=epoch;
            callback=new Choreographer.FrameCallback(){@Override public void doFrame(long frameTimeNanos){
                if(!samples.active(epoch)||scheduledEpoch!=epoch)return;
                samples.callback(epoch,frameTimeNanos);
                if(samples.active(epoch))Choreographer.getInstance().postFrameCallback(this);
            }};
            Choreographer.getInstance().postFrameCallback(callback);
        }};
        if(Looper.myLooper()==Looper.getMainLooper())change.run();
        else if(!main.post(change))throw new IllegalStateException("display callback owner rejected task");
    }
    public static int[] snapshot(){return samples.snapshot();}
}
