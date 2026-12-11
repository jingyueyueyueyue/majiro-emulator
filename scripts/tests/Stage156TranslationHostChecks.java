package org.majiro.player;

import android.content.Context;
import android.os.SystemClock;
import com.sun.net.httpserver.HttpServer;
import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Field;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import org.json.JSONArray;
import org.json.JSONObject;

public final class Stage156TranslationHostChecks {
    private static int checks;
    private static void check(boolean value,String why){++checks;if(!value)throw new AssertionError(why);}
    private static String query(String id)throws Exception{
        return new JSONObject().put("game","fixture-game").put("lines",new JSONArray()
            .put(new JSONObject().put("id",id).put("text","原文"))).toString();
    }
    private static String lookup(Context context,String id)throws Exception{
        return TranslationService.call(context,"lookup",new JSONObject().put("game","fixture-game").put("id",id).toString());
    }
    private static long number(Context context,String action){return Long.parseLong(TranslationService.call(context,action,""));}
    private static void retryAfter(long value)throws Exception{
        Field field=TranslationService.class.getDeclaredField("retryAfter");field.setAccessible(true);field.setLong(null,value);
    }
    public static void main(String[] args)throws Exception{
        Context context=new Context(new File(args[0]));
        TranslationService.call(context,"clear","");
        long settingsLoads=TranslationSettings.loads;
        number(context,"sequence");number(context,"failure_sequence");
        check(TranslationSettings.loads==settingsLoads,"sequence polling reloads settings");
        HttpServer server=HttpServer.create(new InetSocketAddress("127.0.0.1",0),0);
        server.createContext("/v1/chat/completions",exchange->{
            try{
                InputStream input=exchange.getRequestBody();
                while(input.read()!=-1){}
                String translation=new JSONObject().put("translations",new JSONArray().put(new JSONObject()
                    .put("id","line-ok").put("text","译文"))).toString().replace("\"","\\\"");
                byte[] response=("{\"choices\":[{\"message\":{\"content\":\""+translation+"\"}}]}")
                    .getBytes(StandardCharsets.UTF_8);
                exchange.sendResponseHeaders(200,response.length);
                try(OutputStream output=exchange.getResponseBody()){output.write(response);}
            }catch(Exception error){exchange.close();}
        });
        server.start();
        TranslationSettings.current.url="http://127.0.0.1:"+server.getAddress().getPort()+"/v1";
        long before=number(context,"sequence"),failures=number(context,"failure_sequence");
        check(TranslationService.call(context,"submit",query("line-ok")).equals("queued"),"legacy submit action");
        long deadline=System.currentTimeMillis()+5000;
        while(number(context,"sequence")==before&&System.currentTimeMillis()<deadline)Thread.sleep(10);
        check(number(context,"sequence")==before+1,"successful batch completion sequence");
        check(number(context,"failure_sequence")==failures&&lookup(context,"line-ok").equals("译文"),"successful completion state");
        JSONObject config=new JSONObject(TranslationService.call(context,"config",""));
        check(config.getLong("sequence")==before+1&&config.getLong("failure_sequence")==failures
            &&config.has("fallback_after")&&config.has("retry_after"),"config sequence compatibility fields");
        int fileReads=context.fileReads;
        check(lookup(context,"missing").isEmpty()&&lookup(context,"missing").isEmpty(),"negative lookup result");
        check(context.fileReads==fileReads+1,"missing cache entry avoids repeated directory/stat work");
        retryAfter(SystemClock.elapsedRealtime()+30000);
        long unavailableBefore=number(context,"sequence");
        check(TranslationService.call(context,"submit",query("line-retry")).equals("retry"),"legacy retry action");
        check(number(context,"sequence")==unavailableBefore+1&&number(context,"failure_sequence")==unavailableBefore+1,
            "retry publishes a failure completion");
        check(number(context,"fallback_after")>0&&number(context,"fallback_after")<=1500,"bounded display fallback deadline");
        check(number(context,"retry_after")>0&&number(context,"retry_after")<=30000,"network retry remains separately bounded");
        DiagnosticLog.messages.clear();
        TranslationService.call(context,"display_status",new JSONObject().put("translated",1).put("fallback",0).toString());
        TranslationService.call(context,"display_status",new JSONObject().put("translated",1).put("fallback",0).toString());
        check(DiagnosticLog.messages.size()==1,"display log immediate duplicate was not throttled");
        SystemClock.now+=2000;
        TranslationService.call(context,"display_status",new JSONObject().put("translated",2).put("fallback",0).toString());
        check(DiagnosticLog.messages.size()==2,"display log interval");
        check(TranslationService.call(context,"status","") instanceof String,"legacy status action");
        check(TranslationService.call(context,"waiting","").equals("ok"),"legacy waiting action");
        check(TranslationService.call(context,"clear","").equals("cleared"),"legacy clear action");
        check(number(context,"failure_sequence")==0&&number(context,"fallback_after")==0,"clear resets availability");
        server.stop(0);
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"fallback_delay_ms\":1500,\"display_log_interval_ms\":2000}");
        System.exit(0);
    }
}
