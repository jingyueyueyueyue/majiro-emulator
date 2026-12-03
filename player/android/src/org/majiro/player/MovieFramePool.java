package org.majiro.player;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Iterator;

/** Bounded direct storage. A slot is never reused while any frame owner holds it. */
final class MovieFramePool {
    static final class Slot {
        final MovieFramePool owner;
        ByteBuffer buffer;
        MovieFrame frame;
        Slot(MovieFramePool owner,int bytes){this.owner=owner;buffer=ByteBuffer.allocateDirect(bytes);}
    }
    private final ArrayList<Slot> slots=new ArrayList<Slot>();
    private final int maximumSlots;
    private final long maximumBytes;
    private long allocatedBytes,allocations;
    private boolean closed;

    MovieFramePool(int maximumSlots,long maximumBytes) {
        if(maximumSlots<=0||maximumBytes<=0)throw new IllegalArgumentException("movie pool bounds");
        this.maximumSlots=maximumSlots;this.maximumBytes=maximumBytes;
    }
    synchronized MovieFrame acquire(int width,int height,int sequence) {
        int bytes=MovieFrame.byteSize(width,height);
        if(sequence<=0)throw new IllegalArgumentException("movie frame sequence");
        if(closed||bytes>maximumBytes)return null;
        for(Slot slot:slots)if(slot.frame==null&&slot.buffer.capacity()>=bytes) {
            slot.frame=new MovieFrame(width,height,sequence,slot);return slot.frame;
        }
        // Free undersized slots before a resolution change. Retained frames
        // keep their old allocation until their final owner releases it.
        for(Iterator<Slot> it=slots.iterator();it.hasNext();) {
            Slot slot=it.next();
            if(slot.frame==null){allocatedBytes-=slot.buffer.capacity();slot.buffer=null;it.remove();}
        }
        if(slots.size()>=maximumSlots||bytes>maximumBytes-allocatedBytes)return null;
        Slot slot;
        try{slot=new Slot(this,bytes);}catch(OutOfMemoryError pressure){return null;}
        ++allocations;allocatedBytes+=bytes;slots.add(slot);
        slot.frame=new MovieFrame(width,height,sequence,slot);return slot.frame;
    }
    synchronized void recycle(Slot slot,MovieFrame frame) {
        if(slot.frame!=frame)throw new IllegalStateException("movie pool frame ownership changed");
        slot.frame=null;
        if(closed){allocatedBytes-=slot.buffer.capacity();slot.buffer=null;slots.remove(slot);}
    }
    synchronized void close() {
        closed=true;
        for(Iterator<Slot> it=slots.iterator();it.hasNext();) {
            Slot slot=it.next();
            if(slot.frame==null){allocatedBytes-=slot.buffer.capacity();slot.buffer=null;it.remove();}
        }
    }
    synchronized long allocatedBytes(){return allocatedBytes;}
    synchronized long allocations(){return allocations;}
}
