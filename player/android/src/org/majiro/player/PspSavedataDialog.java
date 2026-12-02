package org.majiro.player;

import android.app.Activity;
import android.app.AlertDialog;
import android.widget.ArrayAdapter;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import java.util.ArrayList;
import org.json.JSONArray;
import org.json.JSONObject;

/** Target namespace list, with a separate real confirmation for each entry. */
final class PspSavedataDialog {
    private PspSavedataDialog(){}
    static AlertDialog show(Activity activity,ModalDialogState.Request request,ModalDialogState state){
        try{
            JSONObject payload=new JSONObject(request.message);
            if(payload.getInt("schema")!=1||!payload.getString("scope").equals("target-namespace-all-partitions"))
                throw new IllegalArgumentException("savedata list scope");
            JSONArray entries=payload.getJSONArray("entries");ArrayList<String> labels=new ArrayList<>();
            for(int n=0;n<entries.length();n++){
                JSONObject row=entries.getJSONObject(n);
                labels.add(row.getString("title")+" · "+(row.getString("variant").equals("original")?"原文":"本地版本")
                    +(row.optBoolean("active")?" · 当前存档":"")+"\n"+row.getInt("records")+" 条存档记录"
                    +"\n"+android.text.format.DateFormat.format("yyyy-MM-dd HH:mm",row.getLong("modified")));
            }
            LinearLayout panel=new LinearLayout(activity);panel.setOrientation(LinearLayout.VERTICAL);
            int padding=Ui.dp(activity,16);panel.setPadding(padding,padding,padding,padding);
            TextView scope=new TextView(activity);scope.setText("此处列出本应用保存的全部游戏存档。");panel.addView(scope);
            TextView notice=new TextView(activity);notice.setText(payload.optString("notice",entries.length()==0?"没有存档":"请选择要删除的存档"));panel.addView(notice);
            ListView list=new ListView(activity);list.setChoiceMode(ListView.CHOICE_MODE_SINGLE);
            list.setAdapter(new ArrayAdapter<String>(activity,android.R.layout.simple_list_item_single_choice,labels));
            panel.addView(list,new LinearLayout.LayoutParams(-1,Ui.dp(activity,280)));
            int[] selected={-1};
            AlertDialog dialog=new AlertDialog.Builder(activity).setTitle("全部存档 · 删除")
                .setView(panel).setCancelable(false).setPositiveButton("删除所选",null)
                .setNegativeButton("返回游戏",(owner,which)->{
                    if(state.owns(request))state.completeData(request,"{\"action\":\"close\"}");
                }).create();
            if(!request.draft.isEmpty())for(int n=0;n<entries.length();n++)
                if(entries.getJSONObject(n).getString("id").equals(request.draft)){selected[0]=n;list.setItemChecked(n,true);}
            list.setOnItemClickListener((parent,view,position,id)->{
                if(!state.owns(request))return;selected[0]=position;
                try{request.draft=entries.getJSONObject(position).getString("id");}
                catch(Exception error){throw new IllegalArgumentException(error);}
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(true);
            });
            dialog.setOnShowListener(owner->{
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(selected[0]>=0);
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(view->{
                    if(!state.owns(request)||selected[0]<0)return;
                    try{
                        JSONObject row=entries.getJSONObject(selected[0]);String token=row.getString("id");
                        new AlertDialog.Builder(activity).setTitle("确认删除存档")
                            .setMessage(row.getString("title")+"\n"+row.getInt("records")+" 条存档记录\n删除这份存档中的全部记录和设置？")
                            .setNegativeButton("保留",(confirmation,which)->{})
                            .setPositiveButton("删除",(confirmation,which)->{
                                if(!state.owns(request))return;
                                try{state.completeData(request,new JSONObject().put("action","delete").put("id",token).toString());dialog.dismiss();}
                                catch(Exception error){state.fail(request,error.toString());}
                            }).show();
                    }catch(Exception error){state.fail(request,error.toString());}
                });
            });
            dialog.show();return dialog;
        }catch(Exception error){throw new IllegalArgumentException("Cannot show all savedata list",error);}
    }
}
