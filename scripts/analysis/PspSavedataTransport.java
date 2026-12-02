package org.majiro.player;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.File;
import java.util.HashMap;
import org.json.JSONObject;

/** Test boundary: production namespace backend over newline JSON, real files. */
public final class PspSavedataTransport {
    public static void main(String[] args)throws Exception{
        PspSavedataStore store=new PspSavedataStore(new File(args[0]),new File(args[1]),new HashMap<String,String>());
        BufferedReader input=new BufferedReader(new InputStreamReader(System.in,"UTF-8"));
        for(String line;(line=input.readLine())!=null;){
            JSONObject output=new JSONObject();
            try{
                String request=new JSONObject(line).getString("request"),result;
                if(request.startsWith("fixture_fail_sync ")){
                    // Declared Android fsync boundary, never a production request.
                    android.system.Os.class.getField("failAt").setInt(null,Integer.parseInt(request.substring(18)));
                    result="configured";
                }else if(request.equals("psp_savedata_catalog"))result=store.catalog();
                else if(request.startsWith("psp_savedata_read ")){
                    String[] words=request.split(" ",-1);if(words.length!=3)throw new IllegalArgumentException("read signature");
                    result=store.read(words[1],words[2]);
                }else if(request.startsWith("psp_savedata_delete\n"))result=store.delete(request.substring(20));
                else throw new IllegalArgumentException("unknown fixture transport command");
                output.put("result","OK data\n"+result);
            }catch(Exception error){output.put("error",error.toString());}
            System.out.println(output.toString());System.out.flush();
        }
    }
}
