package org.majiro.player;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;

/** Executable checks of actual target receipt/owner classes; no fake decoder. */
public final class PspMovieReceiptChecks {
    static int checks;
    interface Checked {void run()throws Exception;}
    static void check(boolean condition,String why){++checks;if(!condition)throw new AssertionError(why);}
    static void rejects(Checked body,String why)throws Exception {
        try{body.run();throw new AssertionError(why);}catch(IllegalArgumentException|IllegalStateException expected){++checks;}
    }
    static final class Resource implements MediaSessionOwner.Resource {
        boolean closed,cleanupError;
        @Override public void open(){}
        @Override public void close(){closed=true;}
        @Override public boolean awaitClosed(long timeout){return closed;}
        @Override public boolean isClosed(){return closed;}
        @Override public void checkClosed()throws IOException{if(cleanupError)throw new IOException("actual cleanup error");}
    }
    public static void main(String[] arguments)throws Exception {
        MovieReceipts ledger=new MovieReceipts();
        MovieReceipts.Receipt first=ledger.begin();
        check(Arrays.equals(ledger.status(first.generation),new int[]{1,0,0,0,0,0,0,0,0,0}),"no manufactured startup evidence");
        check(ledger.acquire(first.generation,0)==0,"no decoded frame means no token");
        ledger.ready(first);
        byte[] rgba={1,2,3,4, 5,6,7,8, 9,10,11,12, 13,14,15,16};
        int[] frame=MovieFramePixels.pack(ByteBuffer.wrap(rgba),2,2,1);
        ledger.publish(first,frame);frame[3]=0;
        int token=ledger.acquire(first.generation,0);
        check(token>0,"actual published frame yields token");
        int[] snapshot=ledger.frame(token);
        check(snapshot[0]==2&&snapshot[1]==2&&snapshot[2]==1&&snapshot[3]==0x0c0b0a09,"actual pack preserves sequence and top-down RGBA");
        snapshot[3]=99;
        check(ledger.frame(token)[3]==0x0c0b0a09,"caller cannot mutate held frame");
        ledger.publish(first,MovieFramePixels.pack(ByteBuffer.wrap(rgba),2,2,2));
        check(ledger.frame(token)[2]==1,"decoder advancement does not mutate lease");
        check(ledger.status(first.generation)[6]==2,"receipt reports actual new sequence");
        check(ledger.acquire(first.generation,2)==0,"repeated sequence does not manufacture frame");
        rejects(()->ledger.publish(first,MovieFramePixels.pack(ByteBuffer.wrap(rgba),2,2,2)),"duplicate sequence rejected");
        rejects(()->ledger.release(first.generation+1,token),"wrong generation cannot release lease");
        check(ledger.status(first.generation)[9]==1,"rejected release retains owner");
        ledger.stop(first);
        check(ledger.status(first.generation)[3]==1&&ledger.status(first.generation)[2]==0&&ledger.status(first.generation)[4]==0,"stop request is neither EOF nor release");
        ledger.publish(first,MovieFramePixels.pack(ByteBuffer.wrap(rgba),2,2,3));
        check(ledger.status(first.generation)[6]==2,"late stop frame cannot advance receipt");
        check(ledger.acquire(first.generation,0)==0,"stop prevents new frame acquisitions");
        rejects(()->ledger.forget(first.generation),"pending backend cannot be forgotten");
        ledger.released(first);
        check(ledger.status(first.generation)[4]==1&&ledger.status(first.generation)[5]==0,"actual successful release retained");
        check(ledger.frame(token)[2]==1,"held pixels survive backend closure");
        rejects(()->ledger.forget(first.generation),"live frame leases prevent forgetting");
        ledger.release(first.generation,token);
        rejects(()->ledger.release(first.generation,token),"duplicate release rejected");
        check(ledger.status(first.generation)[9]==0,"actual release clears exactly one lease");
        ledger.forget(first.generation);
        rejects(()->ledger.status(first.generation),"explicit forget removes receipt");
        MovieReceipts.Receipt second=ledger.begin();
        check(second.generation==2,"new backend generation differs");
        ledger.fail(second,"decoder failed");ledger.stop(second);ledger.fail(second,"surface release failed");ledger.released(second);
        check(ledger.status(second.generation)[4]==1&&ledger.status(second.generation)[5]==1,"release latch cannot erase failure");
        check(ledger.error(second.generation).equals("decoder failed; surface release failed"),"decode and cleanup errors retained together");
        rejects(()->ledger.acquire(second.generation,0),"error cannot yield successful frame token");
        check(ledger.status(second.generation)[2]==0,"decode error is not EOF");
        MovieReceipts.Receipt third=ledger.begin();ledger.ready(third);ledger.eof(third);
        check(ledger.status(third.generation)[2]==1&&ledger.status(third.generation)[4]==0,"actual EOF does not manufacture release");
        check(ledger.status(second.generation)[5]==1,"later generation does not erase prior failure");
        MediaSessionOwner<Resource> owner=new MediaSessionOwner<Resource>();
        Resource old=new Resource();check(owner.play(old),"owner started resource");
        old.cleanupError=true;Resource next=new Resource();
        try{owner.play(next);throw new AssertionError("cleanup failure swallowed");}catch(IOException expected){++checks;}
        check(next.closed&&owner.current()==null,"failed cleanup cannot publish replacement");
        MediaSessionOwner<Resource> conditional=new MediaSessionOwner<Resource>();
        Resource current=new Resource();conditional.play(current);
        check(!conditional.stop(new Resource())&&conditional.current()==current,"stale expected owner cannot stop a later generation");
        check(conditional.stop(current)&&conditional.current()==null&&current.closed,"matching expected owner stops exact resource");
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"scope\":\"actual ledger, frame packer and session owner; no Android decoder execution\"}");
    }
}
