package org.majiro.player;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.util.HashMap;
import org.json.JSONObject;

/** Production lifecycle with declared deterministic decoder position boundary. */
public final class PspAudioTransport {
    private static final class Player {
        final int owner;long position;boolean playing;int pauses,starts;
        Player(int owner){this.owner=owner;}
    }
    public static void main(String[] args)throws Exception{
        HashMap<String,Player> players=new HashMap<>();int[] serial={0};int[] stops={0};
        AudioLifecycle<Player> lifecycle=new AudioLifecycle<>(players,new AudioLifecycle.Transport<Player>(){
            public boolean playing(Player p){return p.playing;}
            public boolean pause(Player p){p.playing=false;p.pauses++;return true;}
            public void start(Player p){p.playing=true;p.starts++;}
        });
        BufferedReader input=new BufferedReader(new InputStreamReader(System.in,"UTF-8"));
        for(String line;(line=input.readLine())!=null;){
            JSONObject output=new JSONObject();
            try{
                JSONObject request=new JSONObject(line);String action=request.getString("action"),id=request.optString("id");
                boolean result=true;Player p=players.get(id);
                if(action.equals("play")){
                    if(p!=null){lifecycle.removed(p);stops[0]++;}
                    p=new Player(++serial[0]);players.put(id,p);
                    if(request.optBoolean("paused"))lifecycle.createdPaused(id);
                    else{p.playing=true;p.starts++;lifecycle.started(id);}
                }else if(action.equals("pause"))result=lifecycle.pause(id);
                else if(action.equals("resume"))result=lifecycle.resume(id);
                else if(action.equals("playing"))result=lifecycle.active(id);
                else if(action.equals("stop")){if(p!=null){lifecycle.removed(p);players.remove(id);stops[0]++;}}
                else if(action.equals("advance")){long amount=request.getLong("ms");for(Player value:players.values())if(value.playing)value.position+=amount;}
                else if(action.equals("background"))lifecycle.background();
                else if(action.equals("foreground"))lifecycle.foreground();
                else if(action.equals("complete")){if(p!=null)p.playing=false;}
                else if(!action.equals("snapshot")&&!action.equals("volume")&&!action.equals("pan"))throw new IllegalArgumentException("unsupported fixture action:"+action);
                JSONObject snapshot=new JSONObject();
                for(String key:players.keySet()){
                    Player value=players.get(key);snapshot.put(key,new JSONObject().put("owner",value.owner).put("position",value.position)
                        .put("playing",value.playing).put("active",lifecycle.active(key)).put("pauses",value.pauses).put("starts",value.starts));
                }
                output.put("result",result).put("players",snapshot).put("created",serial[0]).put("stops",stops[0]);
            }catch(Exception error){output.put("error",error.toString());}
            System.out.println(output.toString());System.out.flush();
        }
    }
}
