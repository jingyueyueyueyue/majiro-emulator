package org.majiro.player;

import java.nio.ByteBuffer;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HashMap;
import java.util.Locale;
import org.json.JSONObject;

/** The common FONTCHANGER CP932 profile. No executable or DLL is loaded. */
final class PcFontPatch {
    final String family, file, hookHash;
    final int weight;

    private PcFontPatch(String family,String file,int weight,byte[] hook)throws Exception{
        this.family=family;this.file=file;this.weight=weight;this.hookHash=sha256(hook);
    }
    static String sha256(byte[] bytes)throws Exception{
        byte[] hash=MessageDigest.getInstance("SHA-256").digest(bytes);
        StringBuilder out=new StringBuilder(64);
        for(byte b:hash)out.append(String.format(Locale.ROOT,"%02x",b&255));
        return out.toString();
    }
    private static String decode(byte[] bytes)throws Exception{
        if(bytes.length>=2&&((bytes[0]==(byte)0xff&&bytes[1]==(byte)0xfe)
                ||(bytes[0]==(byte)0xfe&&bytes[1]==(byte)0xff)))
            return StandardCharsets.UTF_16.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString();
        for(String name:new String[]{"UTF-8","windows-31j","GBK"})try{
            return Charset.forName(name).newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString();
        }catch(java.nio.charset.CharacterCodingException ignored){}
        throw new IllegalArgumentException("Cannot read PC font patch hook.ini");
    }
    private static String required(HashMap<String,String> values,String key){
        String value=values.get("font."+key);
        if(value==null||value.isEmpty())throw new IllegalArgumentException("PC font patch missing "+key);
        return value;
    }
    private static int number(HashMap<String,String> values,String key){
        String value=required(values,key);
        if(!value.matches("[0-9]{1,4}"))throw new IllegalArgumentException("PC font patch invalid "+key);
        return Integer.parseInt(value);
    }
    static PcFontPatch parse(byte[] hook)throws Exception{
        if(hook==null)return null;
        if(hook.length>65536)throw new IllegalArgumentException("PC font patch hook.ini exceeds 64 KiB");
        String text=decode(hook);
        if(text.startsWith("\ufeff"))text=text.substring(1);
        HashMap<String,String> values=new HashMap<>();
        String section="";
        boolean duplicates=false;
        for(String raw:text.split("\\r?\\n")){
            String line=raw.trim();
            if(line.isEmpty()||line.startsWith("#")||line.startsWith(";"))continue;
            if(line.startsWith("[")&&line.endsWith("]")){
                section=line.substring(1,line.length()-1).trim().toLowerCase(Locale.ROOT);continue;
            }
            int split=line.indexOf('=');
            if(split<1)continue;
            String key=section+"."+line.substring(0,split).trim().toLowerCase(Locale.ROOT);
            String value=line.substring(split+1).trim();
            if(value.length()>=2&&value.startsWith("\"")&&value.endsWith("\""))
                value=value.substring(1,value.length()-1);
            if(values.put(key,value)!=null)duplicates=true;
        }
        String dll=values.get("global.loaddll");
        if(dll==null||!dll.equalsIgnoreCase("FONTCHANGER.dll"))return null;
        if(duplicates)throw new IllegalArgumentException("Duplicate PC font patch setting");
        if(number(values,"charset")!=128)throw new IllegalArgumentException(
            "This PC font patch profile requires CHARSET=128 (CP932)");
        for(String flag:new String[]{"a","ia","w"})if(number(values,flag)!=1)
            throw new IllegalArgumentException("Unsupported FONTCHANGER mode: "+flag);
        if(number(values,"iw")!=0||number(values,"heightscalefactor")!=100||
                number(values,"widthscalefactor")!=100)
            throw new IllegalArgumentException("Unsupported FONTCHANGER wide/scale profile");
        String file=required(values,"fontfilename").replace('\\','/');
        if(file.length()>240||file.startsWith("/")||file.indexOf(':')>=0||
                file.indexOf('\0')>=0||!file.toLowerCase(Locale.ROOT).endsWith(".ttf"))
            throw new IllegalArgumentException("PC patch font must be a relative TTF file");
        for(String part:file.split("/",-1))if(part.isEmpty()||part.equals(".")||part.equals(".."))
            throw new IllegalArgumentException("PC patch font path escapes the game directory");
        for(int i=0;i<file.length();i++)if(file.charAt(i)<32||file.charAt(i)==127)
            throw new IllegalArgumentException("PC patch font path control character");
        String family=required(values,"fontname");
        if(family.length()>128)throw new IllegalArgumentException("PC patch font family length");
        int weight=number(values,"weight");
        if(weight<100||weight>900)throw new IllegalArgumentException("PC patch font weight");
        return new PcFontPatch(family,file,weight,hook);
    }
    String configuration(byte[] font)throws Exception{
        if(font==null||font.length<12||font.length>32*1024*1024||
                font[0]!=0||font[1]!=1||font[2]!=0||font[3]!=0)
            throw new IllegalArgumentException("PC patch TTF is missing or invalid: "+file);
        return new JSONObject().put("kind","fontchanger_cp932_v1").put("hook_sha256",hookHash)
            .put("font_sha256",sha256(font)).put("font_file",file).put("font_family",family)
            .put("weight",weight).toString();
    }
}
