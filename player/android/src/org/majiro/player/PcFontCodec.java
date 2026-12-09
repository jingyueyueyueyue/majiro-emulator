package org.majiro.player;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.CharBuffer;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.concurrent.ConcurrentHashMap;

/** Byte identities in the VM; ordinary CP932 codepoints at display boundaries. */
final class PcFontCodec {
    private static final Charset CP932=Charset.forName("windows-31j");
    private final ConcurrentHashMap<Integer,String> decoded=new ConcurrentHashMap<>();
    private static String decodeStrict(byte[] bytes,Charset charset)throws Exception{
        return charset.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
            .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString();
    }
    private static byte[] encodeStrict(String text,Charset charset)throws Exception{
        ByteBuffer buffer=charset.newEncoder().onMalformedInput(CodingErrorAction.REPORT)
            .onUnmappableCharacter(CodingErrorAction.REPORT).encode(CharBuffer.wrap(text));
        byte[] result=new byte[buffer.remaining()];buffer.get(result);return result;
    }
    String decode(byte[] raw)throws Exception{
        StringBuilder out=new StringBuilder(raw.length);
        for(int at=0;at<raw.length;){
            int first=raw[at]&255;
            int count=((first>=0x81&&first<=0x9f)||(first>=0xe0&&first<=0xfc))?2:1;
            if(at+count>raw.length)throw new IllegalArgumentException("Truncated PC patch CP932 sequence");
            int unit=count==1?first:(first<<8)|(raw[at+1]&255);
            String value=decoded.get(unit);
            if(value==null){
                byte[] bytes=Arrays.copyOfRange(raw,at,at+count);
                value=decodeStrict(bytes,CP932);
                if(!Arrays.equals(bytes,encodeStrict(value,CP932)))
                    value=new String(Character.toChars(0xf0000+unit));
                decoded.put(unit,value);
            }
            out.append(value);at+=count;
        }
        return out.toString();
    }
    byte[] encode(String text)throws Exception{
        ByteArrayOutputStream out=new ByteArrayOutputStream();
        int plain=0;
        for(int at=0;at<text.length();){
            int cp=text.codePointAt(at),count=Character.charCount(cp);
            if(cp>=0xf0000&&cp<=0xfffff){
                if(at>plain)out.write(encodeStrict(text.substring(plain,at),CP932));
                int unit=cp-0xf0000;
                if(unit>255)out.write(unit>>>8);
                out.write(unit&255);plain=at+count;
            }
            at+=count;
        }
        if(plain<text.length())out.write(encodeStrict(text.substring(plain),CP932));
        return out.toByteArray();
    }
    String display(String text)throws Exception{
        StringBuilder out=null;
        for(int at=0;at<text.length();){
            int cp=text.codePointAt(at),count=Character.charCount(cp);
            if(cp>=0xf0000&&cp<=0xfffff){
                if(out==null){out=new StringBuilder(text.length());out.append(text,0,at);}
                int unit=cp-0xf0000;
                byte[] bytes=unit>255?new byte[]{(byte)(unit>>>8),(byte)unit}:new byte[]{(byte)unit};
                out.append(decodeStrict(bytes,CP932));
            }else if(out!=null)out.appendCodePoint(cp);
            at+=count;
        }
        return out==null?text:out.toString();
    }
    byte[] convert(byte[] text,String from,String to)throws Exception{
        if(from.equalsIgnoreCase("windows-31j")&&to.equalsIgnoreCase("UTF-8"))
            return decode(text).getBytes(StandardCharsets.UTF_8);
        if(from.equalsIgnoreCase("UTF-8")&&to.equalsIgnoreCase("windows-31j"))
            return encode(decodeStrict(text,StandardCharsets.UTF_8));
        return TextCodec.convert(text,from,to);
    }
}
