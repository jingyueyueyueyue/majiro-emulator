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
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Future;
import java.util.concurrent.FutureTask;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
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
    private static ThreadPoolExecutor worker()throws Exception{
        Field field=TranslationService.class.getDeclaredField("WORKER");field.setAccessible(true);
        return (ThreadPoolExecutor)field.get(null);
    }
    private static void drain()throws Exception{
        worker().submit(()->{}).get(5,TimeUnit.SECONDS);
    }
    private static final class Reply {
        final String id,text;
        final int status;
        final CountDownLatch entered=new CountDownLatch(1),release=new CountDownLatch(1);
        Reply(String id,String text,int status){this.id=id;this.text=text;this.status=status;}
        void await()throws Exception{check(entered.await(5,TimeUnit.SECONDS),"loopback never received "+id);}
    }
    private static volatile Reply held;
    private static Reply start(Context context,String id,String text,int status)throws Exception{
        Reply reply=new Reply(id,text,status);
        held=reply;
        check(TranslationService.call(context,"submit",query(id)).equals("queued"),"queue "+id);
        reply.await();
        return reply;
    }
    private static void staleResponse(Context context,int status)throws Exception{
        String id="reuse-"+status;
        ThreadPoolExecutor executor=worker();
        Reply old=start(context,id,"stale",status);
        check(TranslationService.call(context,"submit",query("discard-"+status)).equals("queued"),"queue old follower");
        long before=number(context,"sequence");
        for(int turn=0;turn<16;++turn){
            check(TranslationService.call(context,"clear","").equals("cleared"),"clear during request");
            ++before;
            check(number(context,"sequence")==before,"clear publishes just one completion");
            check(worker()==executor&&executor.getLargestPoolSize()==1&&executor.getQueue().isEmpty(),
                "clear replaced the serial worker or kept an old job");
            check(TranslationService.call(context,"status","").equals("未启用"),"clear kept a stale busy state");
            if(turn<15)check(TranslationService.call(context,"submit",query(id)).equals("queued"),"resubmit after clear");
        }
        TranslationService.call(context,"waiting","");
        String waiting=TranslationService.call(context,"status","");
        // Observe the old task's finally block before the new job changes status.
        Future<String> afterOld=executor.submit(()->TranslationService.call(context,"status",""));
        Reply current=new Reply(id,"current",200);
        held=current;
        check(TranslationService.call(context,"submit",query(id)).equals("queued"),"claim same ID after clear");
        check(TranslationService.call(context,"submit",query(id)).equals("cached"),"queued replacement duplicated");
        check(executor.getQueue().size()==2&&current.entered.getCount()==1,"old request was not serialized");
        old.release.countDown();
        check(afterOld.get(5,TimeUnit.SECONDS).equals(waiting),"old request changed waiting status");
        current.await();
        check(executor.getQueue().isEmpty(),"replacement queue did not drain in order");
        check(number(context,"sequence")==before&&number(context,"failure_sequence")==0,
            "old request changed completion or failure sequence");
        check(number(context,"retry_after")==0&&number(context,"fallback_after")==0,"stale retry or fallback");
        check(lookup(context,id).isEmpty()&&lookup(context,"discard-"+status).isEmpty(),"stale cache publication");
        TranslationSettings settings=TranslationSettings.current;
        String key=new TranslationCacheKeys().get(settings.url,settings.model,"fixture-game",id);
        check(!new File(context.getFilesDir(),"translation-cache/"+key+".json").exists(),"old disk result");
        check(TranslationService.call(context,"submit",query(id)).equals("cached"),"old cleanup removed replacement claim");
        current.release.countDown();drain();
        check(number(context,"sequence")==before+1&&lookup(context,id).equals("current"),"replacement completion");
        TranslationService.call(context,"clear","");
        check(lookup(context,id).equals("current"),"clear lost the committed disk cache");
    }
    private static void clearDuringLookup(Context context)throws Exception{
        CountDownLatch reading=new CountDownLatch(1),resume=new CountDownLatch(1);
        Context slow=new Context(context.getFilesDir()){
            @Override public File getFilesDir(){
                reading.countDown();
                try{if(!resume.await(5,TimeUnit.SECONDS))throw new AssertionError("cache read blocked clear");}
                catch(InterruptedException error){throw new AssertionError(error);}
                return super.getFilesDir();
            }
        };
        FutureTask<String> submission=new FutureTask<>(()->TranslationService.call(slow,"submit",query("slow-read")));
        new Thread(submission).start();
        check(reading.await(5,TimeUnit.SECONDS),"missing cache read");
        TranslationService.call(context,"clear","");
        resume.countDown();
        check(submission.get(5,TimeUnit.SECONDS).isEmpty(),"old submit crossed clear");
        int reads=context.fileReads;
        check(lookup(context,"slow-read").isEmpty()&&context.fileReads==reads+1,"stale negative cache entry");
    }
    private static void clearDuringStore(Context context)throws Exception{
        // Prime the negative entry so the worker's cache write is the first
        // operation to ask this context for a directory.
        check(lookup(context,"slow-write").isEmpty(),"unexpected cache entry");
        CountDownLatch writing=new CountDownLatch(1),resume=new CountDownLatch(1);
        Context slow=new Context(context.getFilesDir()){
            @Override public File getFilesDir(){
                writing.countDown();
                try{if(!resume.await(5,TimeUnit.SECONDS))throw new AssertionError("cache write blocked clear");}
                catch(InterruptedException error){throw new AssertionError(error);}
                return super.getFilesDir();
            }
        };
        check(TranslationService.call(slow,"submit",query("slow-write")).equals("queued"),"queue slow write");
        check(writing.await(5,TimeUnit.SECONDS),"worker did not start cache write");
        TranslationService.call(context,"clear","");
        long cleared=number(context,"sequence");
        resume.countDown();drain();
        check(lookup(context,"slow-write").isEmpty()&&number(context,"sequence")==cleared,"stale disk commit");
        File directory=new File(context.getFilesDir(),"translation-cache");
        check(directory.listFiles((folder,name)->name.endsWith(".writing")).length==0,"orphan cache temporary");
    }
    private static void rejection(Context context)throws Exception{
        Reply first=start(context,"gate","gate",200);
        for(int i=0;i<8;++i)
            check(TranslationService.call(context,"submit",query("fill-"+i)).equals("queued"),"queue capacity");
        long before=number(context,"sequence");
        check(TranslationService.call(context,"submit",query("rejected")).equals("busy"),"full queue rejection");
        check(number(context,"sequence")==before+1&&number(context,"failure_sequence")==before+1&&
              number(context,"fallback_after")==1500&&number(context,"retry_after")==0,"busy deadlines");
        Reply last=new Reply("fill-7","last",200);
        held=last;
        first.release.countDown();last.await();
        check(TranslationService.call(context,"submit",query("rejected")).equals("queued"),"rejection leaked pending ID");
        last.release.countDown();drain();
        check(!lookup(context,"rejected").isEmpty(),"rejected ID did not complete on retry");
        TranslationService.call(context,"clear","");
    }
    public static void main(String[] args)throws Exception{
        Context context=new Context(new File(args[0]));
        TranslationService.call(context,"clear","");
        long settingsLoads=TranslationSettings.loads;
        number(context,"sequence");number(context,"failure_sequence");
        check(TranslationSettings.loads==settingsLoads,"sequence polling reloads settings");
        HttpServer server=HttpServer.create(new InetSocketAddress("127.0.0.1",0),0);
        server.createContext("/v1/chat/completions",exchange->{
            try(InputStream input=exchange.getRequestBody()){
                JSONObject body=new JSONObject(new String(input.readAllBytes(),StandardCharsets.UTF_8));
                String content=body.getJSONArray("messages").getJSONObject(1).getString("content");
                String id=new JSONObject(content).getJSONArray("lines").getJSONObject(0).getString("id");
                Reply reply=held;
                int status=200;
                String text="译文";
                if(reply!=null&&reply.id.equals(id)){
                    reply.entered.countDown();
                    if(!reply.release.await(10,TimeUnit.SECONDS))throw new AssertionError("loopback release timeout");
                    status=reply.status;text=reply.text;
                }
                String translation=new JSONObject().put("translations",new JSONArray().put(new JSONObject()
                    .put("id",id).put("text",text))).toString().replace("\"","\\\"");
                byte[] response=("{\"choices\":[{\"message\":{\"content\":\""+translation+"\"}}]}")
                    .getBytes(StandardCharsets.UTF_8);
                exchange.sendResponseHeaders(status,response.length);
                try(OutputStream output=exchange.getResponseBody()){output.write(response);}
            }catch(Exception error){exchange.close();}
        });
        server.start();
        try{
            TranslationSettings.current.url="http://127.0.0.1:"+server.getAddress().getPort()+"/v1";
            runChecks(context);
        }finally{
            TranslationService.call(context,"clear","");
            server.stop(0);
            worker().shutdownNow();
        }
        System.out.println("{\"status\":\"passed\",\"checks\":"+checks+",\"fallback_delay_ms\":1500,\"display_log_interval_ms\":2000}");
    }
    private static void runChecks(Context context)throws Exception{
        long before=number(context,"sequence"),failures=number(context,"failure_sequence");
        check(TranslationService.call(context,"submit",query("line-ok")).equals("queued"),"legacy submit action");
        drain();
        check(number(context,"sequence")==before+1,"successful batch completion sequence");
        check(number(context,"failure_sequence")==failures&&lookup(context,"line-ok").equals("译文"),"successful completion state");
        JSONObject config=new JSONObject(TranslationService.call(context,"config",""));
        check(config.getLong("sequence")==before+1&&config.getLong("failure_sequence")==failures
            &&config.has("fallback_after")&&config.has("retry_after"),"config sequence compatibility fields");
        int fileReads=context.fileReads;
        check(lookup(context,"missing").isEmpty()&&lookup(context,"missing").isEmpty(),"negative lookup result");
        check(context.fileReads==fileReads+1,"missing cache entry avoids repeated directory/stat work");
        clearDuringLookup(context);
        clearDuringStore(context);
        staleResponse(context,200);
        staleResponse(context,503);
        rejection(context);
        Reply failure=start(context,"provider-failure","ignored",503);
        failure.release.countDown();drain();
        check(number(context,"retry_after")==30000&&number(context,"fallback_after")==1500,"current provider failure");
        long unavailableBefore=number(context,"sequence");
        check(TranslationService.call(context,"submit",query("line-retry")).equals("retry"),"legacy retry action");
        check(number(context,"sequence")==unavailableBefore+1&&number(context,"failure_sequence")==unavailableBefore+1,
            "retry publishes a failure completion");
        check(number(context,"fallback_after")>0&&number(context,"fallback_after")<=1500,"bounded display fallback deadline");
        check(number(context,"retry_after")>0&&number(context,"retry_after")<=30000,"network retry remains separately bounded");
        SystemClock.now+=30000;
        check(TranslationService.call(context,"submit",query("line-retry")).equals("queued"),"expired retry");
        drain();
        check(number(context,"fallback_after")==0&&!lookup(context,"line-retry").isEmpty(),"retry did not publish");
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
    }
}
