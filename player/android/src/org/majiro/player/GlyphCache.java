package org.majiro.player;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;

/** Retain line and per-glyph masks within one byte budget and entry limit. */
final class GlyphCache {
    private static final int MAX_COMPOSE_SAMPLES=16*1024*1024;

    private static final class LineKey {
        final Object face;
        final String layout;
        LineKey(Object face,String layout){this.face=face;this.layout=layout;}
        @Override public int hashCode(){return 31*System.identityHashCode(face)+layout.hashCode();}
        @Override public boolean equals(Object other){
            if(!(other instanceof LineKey))return false;
            LineKey key=(LineKey)other;
            return face==key.face&&layout.equals(key.layout);
        }
    }

    private static final class GlyphKey {
        final Object face;
        final int height,quality,codePoint;
        GlyphKey(Object face,int height,int quality,int codePoint){
            this.face=face;this.height=height;this.quality=quality;this.codePoint=codePoint;
        }
        @Override public int hashCode(){
            int result=System.identityHashCode(face);
            result=31*result+height;result=31*result+quality;
            return 31*result+codePoint;
        }
        @Override public boolean equals(Object other){
            if(!(other instanceof GlyphKey))return false;
            GlyphKey key=(GlyphKey)other;
            return face==key.face&&height==key.height&&quality==key.quality&&codePoint==key.codePoint;
        }
    }

    private static final class Entry {
        final int[] pixels;
        final long cost;
        Entry(int[] pixels,long cost){this.pixels=pixels;this.cost=cost;}
    }

    private final LinkedHashMap<Object,Entry> entries=new LinkedHashMap<>(32,.75f,true);
    private final int entryLimit;
    private final long byteLimit;
    private long bytes;

    GlyphCache(int entryLimit,long byteLimit){
        if(entryLimit<=0||byteLimit<0)throw new IllegalArgumentException("glyph cache budget");
        this.entryLimit=entryLimit;this.byteLimit=byteLimit;
    }

    private static long cost(Object key,int[] pixels){
        return 4L*pixels.length+(key instanceof LineKey?2L*((LineKey)key).layout.length():16L);
    }

    private static int[] mask(int[] pixels){
        if(pixels==null||pixels.length<2)throw new IllegalArgumentException("glyph mask header");
        int width=pixels[0],height=pixels[1];
        if(width<0||height<0||(long)width*height!=pixels.length-2)
            throw new IllegalArgumentException("glyph mask geometry");
        return pixels;
    }

    private int[] getValue(Object key){
        Entry entry=entries.get(key);
        return entry==null?null:entry.pixels;
    }

    private void putValue(Object key,int[] pixels){
        Entry previous=entries.remove(key);
        if(previous!=null)bytes-=previous.cost;
        long size=cost(key,pixels);
        if(size>byteLimit)return;
        Iterator<Map.Entry<Object,Entry>> it=entries.entrySet().iterator();
        while(it.hasNext()&&(entries.size()>=entryLimit||bytes+size>byteLimit)){
            bytes-=it.next().getValue().cost;it.remove();
        }
        entries.put(key,new Entry(pixels,size));bytes+=size;
    }

    synchronized int[] get(Object face,String layout){return getValue(new LineKey(face,layout));}
    synchronized void put(Object face,String layout,int[] pixels){putValue(new LineKey(face,layout),pixels);}

    synchronized int[] getGlyph(Object face,int height,int quality,int codePoint){
        return getValue(new GlyphKey(face,height,quality,codePoint));
    }

    synchronized void putGlyph(Object face,int height,int quality,int codePoint,int[] pixels){
        if(height<=0||quality<=0||!Character.isValidCodePoint(codePoint))
            throw new IllegalArgumentException("glyph cache key");
        putValue(new GlyphKey(face,height,quality,codePoint),mask(pixels));
    }

    /** Compose high-resolution glyph masks at logical positions, then downsample once. */
    static int[] composeLine(int width,int height,int quality,int[] xs,int[] ys,int[][] glyphs){
        if(width<=0||height<=0||quality<=0||xs==null||ys==null||glyphs==null
                ||xs.length!=glyphs.length||ys.length!=glyphs.length)
            throw new IllegalArgumentException("glyph composition geometry");
        long cells=(long)width*height,samples=(long)quality*quality;
        if(samples>MAX_COMPOSE_SAMPLES||cells>MAX_COMPOSE_SAMPLES/samples)
            throw new IllegalArgumentException("glyph composition memory limit");
        int scaledWidth=width*quality,scaledHeight=height*quality;
        int[] canvas=new int[scaledWidth*scaledHeight];
        for(int i=0;i<glyphs.length;++i){
            int[] glyph=glyphs[i];
            if(glyph==null||xs[i]<0)continue;
            mask(glyph);
            int glyphWidth=glyph[0],glyphHeight=glyph[1];
            long originX=(long)xs[i]*quality,originY=(long)ys[i]*quality;
            for(int y=0;y<glyphHeight;++y){
                long targetY=originY+y;
                if(targetY<0||targetY>=scaledHeight)continue;
                for(int x=0;x<glyphWidth;++x){
                    long targetX=originX+x;
                    if(targetX<0||targetX>=scaledWidth)continue;
                    int source=glyph[2+y*glyphWidth+x]&255;
                    if(source==0)continue;
                    int at=(int)targetY*scaledWidth+(int)targetX;
                    int destination=canvas[at];
                    canvas[at]=Math.min(255,source+(destination*(255-source)+127)/255);
                }
            }
        }
        int[] result=new int[(int)cells+2];
        result[0]=width;result[1]=height;
        int count=quality*quality;
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            int total=0;
            for(int sy=0;sy<quality;++sy)for(int sx=0;sx<quality;++sx)
                total+=canvas[(y*quality+sy)*scaledWidth+x*quality+sx];
            result[2+y*width+x]=(total+count/2)/count;
        }
        return result;
    }

    synchronized void clear(){entries.clear();bytes=0;}
    synchronized long bytes(){return bytes;}
    synchronized int size(){return entries.size();}
}
