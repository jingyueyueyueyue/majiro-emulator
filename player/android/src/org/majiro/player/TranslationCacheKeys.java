package org.majiro.player;

import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;

/** Bounded memo of the unchanged on-disk translation identity. */
final class TranslationCacheKeys {
    private static final int MAX_ENTRIES=512,MAX_ID_CHARS=128*1024;
    private static final char[] HEX="0123456789abcdef".toCharArray();
    private final LinkedHashMap<String,String> keys=new LinkedHashMap<String,String>(256,.75f,true);
    private String url,model,game,prefix;
    private int idChars;

    synchronized String get(String nextUrl,String nextModel,String nextGame,String id) throws Exception {
        // Settings and games can change while the process remains alive. Only
        // the memo is invalidated; existing persistent cache filenames survive.
        if(!nextUrl.equals(url)||!nextModel.equals(model)||!nextGame.equals(game)) {
            keys.clear();idChars=0;url=nextUrl;model=nextModel;game=nextGame;
            prefix="zh-CN-dialogue-v3-original\n"+url+"\n"+model+"\n"+game+"\n";
        }
        String ready=keys.get(id);
        if(ready!=null)return ready;
        byte[] raw=MessageDigest.getInstance("SHA-256").digest((prefix+id).getBytes(StandardCharsets.UTF_8));
        char[] encoded=new char[raw.length*2];
        for(int i=0;i<raw.length;++i) {
            int value=raw[i]&255;encoded[2*i]=HEX[value>>>4];encoded[2*i+1]=HEX[value&15];
        }
        ready=new String(encoded);
        if(id.length()>MAX_ID_CHARS)return ready;
        keys.put(id,ready);idChars+=id.length();
        Iterator<Map.Entry<String,String>> oldest=keys.entrySet().iterator();
        while(keys.size()>MAX_ENTRIES||idChars>MAX_ID_CHARS) {
            idChars-=oldest.next().getKey().length();oldest.remove();
        }
        return ready;
    }
}
