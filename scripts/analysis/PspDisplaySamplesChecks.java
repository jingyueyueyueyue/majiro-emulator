package org.majiro.player;

import java.lang.reflect.Field;
import java.util.Arrays;

/** Test actual atomic sample class with explicitly supplied callback events. */
public final class PspDisplaySamplesChecks {
    static int checks;
    static void check(boolean condition,String why){++checks;if(!condition)throw new AssertionError(why);}
    static long clock(int[] sample){return (sample[2]&0xffffffffL)|((sample[3]&0xffffffffL)<<32);}
    public static void main(String[] arguments)throws Exception {
        PspDisplaySamples samples=new PspDisplaySamples();
        check(Arrays.equals(samples.snapshot(),new int[]{0,0,0,0,0}),"initial state has no display evidence");
        int epoch=samples.active(true);
        check(samples.snapshot()[0]==0&&clock(samples.snapshot())==0,"activation alone is not a callback");
        for(int n=0;n<10000;++n)samples.snapshot();
        check(samples.snapshot()[1]==0,"polling cannot advance vcount");
        samples.callback(epoch,0);samples.callback(epoch,-1);
        check(samples.snapshot()[0]==0,"invalid timestamps cannot manufacture readiness");
        long nanos=0x123456789abL*1000+999;
        samples.callback(epoch,nanos);
        check(samples.snapshot()[0]==1&&samples.snapshot()[1]==1&&clock(samples.snapshot())==nanos/1000,"actual callback publishes raw integer microseconds");
        samples.callback(epoch,nanos);samples.callback(epoch,nanos-1);
        check(samples.snapshot()[1]==1&&clock(samples.snapshot())==nanos/1000,"duplicate/backward callback does not advance");
        samples.callback(epoch,nanos+123456789);
        check(samples.snapshot()[1]==2&&clock(samples.snapshot())==(nanos+123456789)/1000,"no fixed refresh interval is substituted");
        int paused=samples.active(false);
        check(samples.snapshot()[0]==0&&samples.snapshot()[1]==2&&clock(samples.snapshot())==0&&paused!=epoch,"pause clears readiness and time, preserving actual count");
        samples.callback(epoch,nanos+500000000);
        check(samples.snapshot()[1]==2,"callback from paused epoch is ignored");
        int resumed=samples.active(true);
        check(samples.snapshot()[0]==0,"resume waits for an actual callback");
        samples.callback(epoch,nanos+600000000);
        check(samples.snapshot()[0]==0,"stale resumed callback cannot become ready");
        samples.callback(resumed,nanos+700000000);
        check(samples.snapshot()[0]==1&&samples.snapshot()[1]==3,"actual resumed callback advances once");
        Field field=PspDisplaySamples.class.getDeclaredField("vcount");field.setAccessible(true);field.setInt(samples,-1);
        samples.callback(resumed,nanos+800000000);
        check(samples.snapshot()[1]==0&&samples.snapshot()[1]-(-1)>0,"signed32 vcount difference works across wrap");
        samples.callback(resumed,Long.MAX_VALUE);
        check(clock(samples.snapshot())==Long.MAX_VALUE/1000,"uint64 microsecond words preserve exact long timestamp without floating point");
        samples.active(false);
        check(clock(samples.snapshot())==0,"pause never exposes old time as a current callback");
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"scope\":\"actual sample class with explicit callback events, no physical display accessed\"}");
    }
}
