package org.majiro.player;

import java.util.HashMap;

/** Target-host movie evidence, independent of the stock Majiro local movie slot.
 * Only actual decoder/GL callbacks publish frames, EOF and resource release.
 */
final class MovieReceipts {
    static final class Receipt {
        final int generation;
        boolean ready,eof,stopRequested,released;
        String error="";
        int[] frame;
        int leases;
        Receipt(int generation){this.generation=generation;}
    }
    private static final class Lease {
        final Receipt owner;
        final int[] frame;
        Lease(Receipt owner,int[] frame){this.owner=owner;this.frame=frame;}
    }
    private final HashMap<Integer,Receipt> receipts=new HashMap<Integer,Receipt>();
    private final HashMap<Integer,Lease> leases=new HashMap<Integer,Lease>();
    private int generation,token;

    synchronized Receipt begin() {
        if(generation==Integer.MAX_VALUE)throw new IllegalStateException("movie generation exhausted");
        Receipt receipt=new Receipt(++generation);
        receipts.put(receipt.generation,receipt);
        return receipt;
    }
    private Receipt require(int generation) {
        Receipt receipt=receipts.get(generation);
        if(receipt==null)throw new IllegalArgumentException("unknown movie generation: "+generation);
        return receipt;
    }
    synchronized void ready(Receipt receipt){require(receipt.generation).ready=true;}
    synchronized void eof(Receipt receipt){require(receipt.generation).eof=true;}
    synchronized void stop(Receipt receipt){require(receipt.generation).stopRequested=true;}
    synchronized void fail(Receipt receipt,String error) {
        if(error==null||error.length()==0)throw new IllegalArgumentException("empty movie error");
        receipt=require(receipt.generation);
        receipt.error=receipt.error.length()==0?error:receipt.error+"; "+error;
    }
    synchronized void released(Receipt receipt) {
        receipt=require(receipt.generation);
        receipt.released=true;
        // Acquired leases keep their own immutable snapshot. Release receipt
        // metadata retains the last real frame sequence and dimensions.
    }
    synchronized void publish(Receipt receipt,int[] frame) {
        receipt=require(receipt.generation);
        if(receipt.released||receipt.stopRequested)return;
        if(frame==null||frame.length<4||frame[0]<=0||frame[1]<=0||frame[2]<=0||
           (long)frame[0]*frame[1]+3!=frame.length)
            throw new IllegalArgumentException("movie frame geometry or sequence");
        if(receipt.frame!=null&&frame[2]<=receipt.frame[2])
            throw new IllegalArgumentException("movie frame sequence did not advance");
        receipt.frame=frame.clone();
    }
    synchronized int[] status(int generation) {
        Receipt receipt=require(generation);
        int[] frame=receipt.frame;
        return new int[]{receipt.generation,receipt.ready?1:0,receipt.eof?1:0,
            receipt.stopRequested?1:0,receipt.released?1:0,receipt.error.length()==0?0:1,
            frame==null?0:frame[2],frame==null?0:frame[0],frame==null?0:frame[1],receipt.leases};
    }
    synchronized String error(int generation){return require(generation).error;}
    synchronized int acquire(int generation,int afterSequence) {
        if(afterSequence<0)throw new IllegalArgumentException("negative movie frame sequence");
        Receipt receipt=require(generation);
        if(receipt.error.length()!=0)throw new IllegalStateException(receipt.error);
        if(receipt.released||receipt.stopRequested||receipt.frame==null||receipt.frame[2]<=afterSequence)return 0;
        if(token==Integer.MAX_VALUE)throw new IllegalStateException("movie frame token exhausted");
        int next=++token;
        leases.put(next,new Lease(receipt,receipt.frame));++receipt.leases;
        return next;
    }
    synchronized int[] frame(int token) {
        Lease lease=leases.get(token);
        if(lease==null)throw new IllegalArgumentException("unknown movie frame token: "+token);
        return lease.frame.clone();
    }
    synchronized void release(int generation,int token) {
        Lease lease=leases.get(token);
        if(lease==null||lease.owner.generation!=generation)
            throw new IllegalArgumentException("stale movie frame release");
        leases.remove(token);--lease.owner.leases;
    }
    synchronized void forget(int generation) {
        Receipt receipt=require(generation);
        if(!receipt.released||receipt.leases!=0)
            throw new IllegalStateException("movie generation still owns resources or acquired frames");
        receipts.remove(generation);
    }
}
