package org.majiro.player;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import org.json.*;

/** Real pre-conversion operands through the production config and byte codec. */
public final class PcFontPatchChecks {
    static int checks;
    static void check(boolean value,String why){checks++;if(!value)throw new AssertionError(why);}
    interface Action{void run()throws Exception;}
    static void rejects(Action action)throws Exception{
        boolean rejected=false;try{action.run();}catch(Exception expected){rejected=true;}
        check(rejected,"invalid PC patch accepted");
    }
    static final TextMode.Resources EMPTY=new TextMode.Resources(){
        public boolean file(String path){return false;}
        public boolean populated(String path){return false;}
    };
    public static void main(String[] args)throws Exception{
        Path folder=Paths.get(args[0]);JSONArray games=new JSONArray();
        for(String label:new String[]{"sumire","kiraoto"}){
            byte[] hook=Files.readAllBytes(folder.resolve(label+".ini"));
            PcFontPatch patch=PcFontPatch.parse(hook);
            check(patch!=null,"real FONTCHANGER not recognized");
            String fontPath=Files.readString(folder.resolve(label+".fontpath"),StandardCharsets.UTF_8);
            String configuration=patch.configuration(Files.readAllBytes(Paths.get(fontPath)));
            PatchManifest manifest=PatchManifest.pcFont(configuration);
            check(TextMode.resolve("auto",manifest,EMPTY).equals("local"),"auto mode");
            check(TextMode.resolve("local",manifest,EMPTY).equals("local"),"local mode");
            check(new JSONObject(manifest.configuration()).getJSONObject("pc_font_patch")
                .getString("font_file").equals(patch.file),"config transport");
            check(manifest.archiveScope("update2.arc",true).equals("original"),"root ARC source identity");
            PcFontCodec codec=new PcFontCodec();int count=0;
            try(DataInputStream in=new DataInputStream(new BufferedInputStream(
                    Files.newInputStream(folder.resolve(label+".operands"))))){
                int total=in.readInt();
                for(int i=0;i<total;i++){
                    byte[] raw=in.readNBytes(in.readInt());
                    String decoded=codec.decode(raw);
                    check(Arrays.equals(codec.encode(decoded),raw),"source bytes changed");
                    String direct=new String(TextCodec.convert(raw,"windows-31j","UTF-8"),StandardCharsets.UTF_8);
                    check(codec.display(decoded).equals(direct),"escaped codepoints reached font");
                    check(Arrays.equals(codec.convert(codec.convert(raw,"windows-31j","UTF-8"),
                        "UTF-8","windows-31j"),raw),"host conversion changed source bytes");
                    count++;
                }
                check(in.read()==-1,"trailing corpus bytes");
            }
            byte[] units=Files.readAllBytes(folder.resolve(label+".units"));
            Files.writeString(folder.resolve(label+".identity"),codec.decode(units),StandardCharsets.UTF_8);
            String text=new String(hook,StandardCharsets.UTF_8);
            String quoted=text.replace(patch.file,"\""+patch.file+"\"");
            check(PcFontPatch.parse(quoted.getBytes(StandardCharsets.UTF_16)).file.equals(patch.file),"UTF16 INI");
            check(PcFontPatch.parse(("\ufeff"+quoted).getBytes(StandardCharsets.UTF_16LE)).file.equals(patch.file),"UTF16 LE INI");
            rejects(()->PcFontPatch.parse(text.replace("CHARSET=128","CHARSET=134").getBytes(StandardCharsets.UTF_8)));
            rejects(()->PcFontPatch.parse(text.replace("WIDTHSCALEFACTOR=100","WIDTHSCALEFACTOR=120").getBytes(StandardCharsets.UTF_8)));
            rejects(()->PcFontPatch.parse(text.replace(patch.file,"../escape.ttf").getBytes(StandardCharsets.UTF_8)));
            rejects(()->PcFontPatch.parse((text+"\nWEIGHT=400\n").getBytes(StandardCharsets.UTF_8)));
            rejects(()->patch.configuration(null));
            rejects(()->codec.decode(new byte[]{(byte)0x81}));
            check(PcFontPatch.parse(text.replace("FONTCHANGER.dll","other.dll").getBytes(StandardCharsets.UTF_8))==null,
                "unrelated hook was treated as font patch");
            check(codec.decode(new byte[]{65}).equals("A"),"failure poisoned converter");
            check(PcFontPatch.parse(("\ufeff"+text).getBytes(StandardCharsets.UTF_8))!=null,"UTF8 BOM");
            games.put(new JSONObject().put("label",label).put("operands",count)
                .put("configuration",new JSONObject(manifest.configuration())));
        }
        check(PcFontPatch.parse(null)==null,"missing hook");
        check(TextMode.resolve("auto",PatchManifest.parse("{\"schema\":1}",true),EMPTY)
            .equals("original"),"ordinary manifest precedence");
        System.out.println(new JSONObject().put("status","passed").put("checks",checks).put("games",games));
    }
}
