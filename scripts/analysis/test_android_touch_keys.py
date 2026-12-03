"""Run real touch controls and Activity against deterministic Android UI boundaries."""
from __future__ import annotations

import os
import argparse
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json
from test_android_keyboard import stubs_from


UI_STUBS = {
"android/R.java": """package android;public class R{
 public static class color{public static int transparent=0;}
 public static class style{public static int Animation_Dialog=1;}
}""",
"android/content/SharedPreferences.java": """package android.content;import java.util.*;
public class SharedPreferences{
 public final Map<String,Object> values=new HashMap<>();
 public boolean getBoolean(String key,boolean fallback){return values.containsKey(key)?(Boolean)values.get(key):fallback;}
 public float getFloat(String key,float fallback){return values.containsKey(key)?(Float)values.get(key):fallback;}
 public Editor edit(){return new Editor();}
 public class Editor{
  public Editor putBoolean(String key,boolean value){values.put(key,value);return this;}
  public Editor putFloat(String key,float value){values.put(key,value);return this;}
  public void apply(){}
 }
}""",
"android/content/res/Resources.java": """package android.content.res;public class Resources{
 public android.util.DisplayMetrics getDisplayMetrics(){return new android.util.DisplayMetrics();}
}""",
"android/util/DisplayMetrics.java": "package android.util;public class DisplayMetrics{public int widthPixels=1280;}",
"android/view/Gravity.java": """package android.view;public class Gravity{
 public static final int CENTER=17,CENTER_VERTICAL=16,RIGHT=5,LEFT=3,BOTTOM=80;
}""",
"android/view/ViewConfiguration.java": """package android.view;public class ViewConfiguration{
 public static ViewConfiguration get(Object owner){return new ViewConfiguration();}public int getScaledTouchSlop(){return 8;}
}""",
"android/view/MotionEvent.java": """package android.view;public class MotionEvent{
 public static final int ACTION_DOWN=0,ACTION_UP=1,ACTION_MOVE=2,ACTION_CANCEL=3,ACTION_POINTER_DOWN=5,ACTION_POINTER_UP=6;
 private final int action,index;private final int[] ids;private final float[] x,y;
 public MotionEvent(int action,int index,int[] ids,float[] x,float[] y){this.action=action;this.index=index;this.ids=ids;this.x=x;this.y=y;}
 public int getActionMasked(){return action;}public int getActionIndex(){return index;}
 public int getPointerId(int index){return ids[index];}
 public int findPointerIndex(int id){for(int i=0;i<ids.length;i++)if(ids[i]==id)return i;return -1;}
 public float getRawX(){return x[0];}public float getRawY(){return y[0];}
 public float getX(int index){return x[index];}public float getY(int index){return y[index];}
 public long getDownTime(){return 100;}
}""",
"android/view/View.java": """package android.view;public class View{
 public static final int VISIBLE=0,GONE=8;public Object parent;public int width=80,height=60,visibility=0;
 private float x,y,alpha=1;private boolean pressed;private CharSequence description;
 private ViewGroup.LayoutParams layout;
 public interface OnClickListener{void onClick(View view);}
 public interface OnTouchListener{boolean onTouch(View view,MotionEvent event);}
 public interface OnLayoutChangeListener{void onLayoutChange(View view,int l,int t,int r,int b,int ol,int ot,int or,int ob);}
 private OnClickListener click;private OnTouchListener touch;
 public void setOnClickListener(OnClickListener listener){click=listener;}
 public void setOnTouchListener(OnTouchListener listener){touch=listener;}
 public OnLayoutChangeListener layoutListener;public void addOnLayoutChangeListener(OnLayoutChangeListener listener){layoutListener=listener;}
 public boolean performClick(){if(click==null)return false;click.onClick(this);return true;}
 public boolean dispatchTouchEvent(MotionEvent event){return touch!=null&&touch.onTouch(this,event);}
 public Object getParent(){return parent;}
 public void setPressed(boolean value){pressed=value;}public boolean isPressed(){return pressed;}
 public void setContentDescription(CharSequence value){description=value;}public CharSequence getContentDescription(){return description;}
 public void setFocusable(boolean value){}public void setClickable(boolean value){}
 public void setMinHeight(int height){}public void setPadding(int l,int t,int r,int b){}
 public void setBackground(Object background){}public void setBackgroundColor(int color){}public void setElevation(float elevation){}
 public float getX(){return x;}public float getY(){return y;}public void setX(float x){this.x=x;}public void setY(float y){this.y=y;}
 public void setAlpha(float alpha){this.alpha=alpha;}public int getWidth(){return width;}public int getHeight(){return height;}
 public void setVisibility(int value){visibility=value;}public int getVisibility(){return visibility;}
 public void setLayoutParams(ViewGroup.LayoutParams params){layout=params;}public ViewGroup.LayoutParams getLayoutParams(){return layout;}
 public void post(Runnable callback){callback.run();}public void postDelayed(Runnable callback,long delay){}public void removeCallbacks(Runnable callback){}
 public ViewPropertyAnimator animate(){return new ViewPropertyAnimator(this);}
}""",
"android/view/ViewPropertyAnimator.java": """package android.view;public class ViewPropertyAnimator{
 private final View view;public ViewPropertyAnimator(View view){this.view=view;}
 public void cancel(){}public void start(){}
 public ViewPropertyAnimator x(float value){view.setX(value);return this;}
 public ViewPropertyAnimator y(float value){view.setY(value);return this;}
 public ViewPropertyAnimator alpha(float value){view.setAlpha(value);return this;}
 public ViewPropertyAnimator setDuration(long duration){return this;}
}""",
"android/view/ViewGroup.java": """package android.view;import java.util.*;public class ViewGroup extends View{
 public final List<View> children=new ArrayList<>();
 public void setMotionEventSplittingEnabled(boolean enabled){}
 public void addView(View view){addView(view,new LayoutParams(-2,-2));}
 public void addView(View view,LayoutParams params){view.parent=this;view.setLayoutParams(params);children.add(view);}
 public void removeView(View view){children.remove(view);view.parent=null;}
 public int getChildCount(){return children.size();}public View getChildAt(int index){return children.get(index);}
 public static class LayoutParams{public static final int MATCH_PARENT=-1;public int width,height;public LayoutParams(int width,int height){this.width=width;this.height=height;}}
}""",
"android/view/Window.java": """package android.view;public class Window{
 public static final int FEATURE_NO_TITLE=1;
 public void addFlags(int flags){}public void setBackgroundDrawableResource(int resource){}
 public void setDimAmount(float value){}public void setGravity(int value){}public void setLayout(int width,int height){}
 public void setWindowAnimations(int value){}
}""",
"android/view/WindowManager.java": """package android.view;public class WindowManager{
 public static class LayoutParams{public static final int FLAG_KEEP_SCREEN_ON=128,FLAG_DIM_BEHIND=2;}
}""",
"android/widget/FrameLayout.java": """package android.widget;public class FrameLayout extends android.view.ViewGroup{
 public FrameLayout(Object owner){width=1280;height=720;}public void setClipChildren(boolean value){}
 public static class LayoutParams extends android.view.ViewGroup.LayoutParams{
  public LayoutParams(int width,int height){super(width,height);}public LayoutParams(int width,int height,int gravity){super(width,height);}
  public void setMargins(int l,int t,int r,int b){}
 }
}""",
"android/widget/LinearLayout.java": """package android.widget;public class LinearLayout extends android.view.ViewGroup{
 public static final int VERTICAL=1;public LinearLayout(Object owner){}public void setOrientation(int orientation){}
 public void setGravity(int gravity){}
 public static class LayoutParams extends android.view.ViewGroup.LayoutParams{
  public LayoutParams(int width,int height){super(width,height);}public LayoutParams(int width,int height,float weight){super(width,height);}
  public void setMargins(int l,int t,int r,int b){}
 }
}""",
"android/widget/ScrollView.java": "package android.widget;public class ScrollView extends FrameLayout{public ScrollView(Object owner){super(owner);}}",
"android/widget/TextView.java": """package android.widget;public class TextView extends android.view.View{
 private CharSequence text="";public TextView(Object owner){}public void setText(CharSequence value){text=value;}public CharSequence getText(){return text;}
 public void setGravity(int gravity){}
}""",
"android/widget/Toast.java": """package android.widget;public class Toast{
 public static final int LENGTH_SHORT=0,LENGTH_LONG=1;public static Toast makeText(Object owner,String text,int duration){return new Toast();}
 public void show(){}
}""",
"android/app/Dialog.java": """package android.app;import android.content.DialogInterface;public class Dialog implements DialogInterface{
 public static Dialog latest;public android.view.View content;private DialogInterface.OnDismissListener listener;
 public Dialog(Object owner){latest=this;}public void requestWindowFeature(int feature){}
 public void setContentView(android.view.View view){content=view;}public void setOnDismissListener(DialogInterface.OnDismissListener listener){this.listener=listener;}
 public void show(){}public void dismiss(){if(listener!=null){DialogInterface.OnDismissListener value=listener;listener=null;value.onDismiss(this);}}
 public android.view.Window getWindow(){return new android.view.Window();}
}""",
"org/majiro/player/Ui.java": """package org.majiro.player;import android.widget.TextView;public class Ui{
 static class Colors{int onAccent=1,accent=2,surface=3,ink=4,muted=5;}
 static Colors colors(Object owner){return new Colors();}
 static int dp(Object owner,float value){return (int)value;}
 static TextView text(Object owner,String label,float size,int color,boolean bold){TextView view=new TextView(owner);view.setText(label);return view;}
 static TextView button(Object owner,String label,Colors colors,boolean accent){return text(owner,label,14,0,true);}
 static Object ripple(Object owner,Colors colors,int color,float radius,boolean outline){return new Object();}
 static Object outlined(Object owner,Colors colors,int color,float radius){return new Object();}
 static void heading(android.view.View view){}
}""",
"org/majiro/player/TranslationSettings.java": """package org.majiro.player;public class TranslationSettings{
 public String mode="original",url="",model="",key="";public int context;
 public static TranslationSettings load(GameActivity activity){return new TranslationSettings();}
 public static void save(GameActivity activity,String mode,String url,String key,String model,int context)throws Exception{}
}""",
"org/majiro/player/TranslationSettingsDialog.java": """package org.majiro.player;public class TranslationSettingsDialog{
 public static void show(GameActivity activity,java.util.concurrent.ExecutorService worker,Runnable changed){}
}""",
"org/majiro/player/TranslationService.java": """package org.majiro.player;public class TranslationService{
 public static String call(GameActivity activity,String command,String value){return "";}
}""",
}


UI_STUBS.update({
"android/content/res/Configuration.java":"package android.content.res;public class Configuration{public int orientation=2;}",
"android/graphics/Rect.java":"package android.graphics;public class Rect{public Rect(int l,int t,int r,int b){}}",
"android/graphics/Paint.java":"""package android.graphics;public class Paint{
 public static final int ANTI_ALIAS_FLAG=1;public static class Align{public static final Align CENTER=new Align();}
 public Paint(int flags){}public void setColor(int value){}public void setAlpha(int value){}
 public void setTextAlign(Align align){}public void setTextSize(float size){}
 public float ascent(){return -12;}public float descent(){return 4;}
}""",
"android/graphics/Canvas.java":"""package android.graphics;public class Canvas{
 public void drawCircle(float x,float y,float radius,Paint paint){}
 public void drawText(String value,float x,float y,Paint paint){}
}""",
"android/view/WindowInsets.java":"""package android.view;public class WindowInsets{
 public int getSystemWindowInsetLeft(){return 0;}public int getSystemWindowInsetTop(){return 0;}
 public int getSystemWindowInsetRight(){return 0;}public int getSystemWindowInsetBottom(){return 0;}
}""",
})
UI_STUBS["android/content/SharedPreferences.java"]=UI_STUBS["android/content/SharedPreferences.java"].replace(
    "public Editor edit()", "public String getString(String key,String fallback){return values.containsKey(key)?(String)values.get(key):fallback;}public Editor edit()"
).replace("public void apply()", "public Editor putString(String key,String value){values.put(key,value);return this;}public Editor putInt(String key,int value){values.put(key,value);return this;}public void apply()")
UI_STUBS["android/content/res/Resources.java"]=UI_STUBS["android/content/res/Resources.java"].replace(
    "public android.util.DisplayMetrics", "public Configuration getConfiguration(){return new Configuration();}public android.util.DisplayMetrics")
UI_STUBS["android/util/DisplayMetrics.java"]=UI_STUBS["android/util/DisplayMetrics.java"].replace(
    "public int widthPixels", "public float density=1;public int widthPixels")
UI_STUBS["android/view/MotionEvent.java"]=UI_STUBS["android/view/MotionEvent.java"].replace(
    "public int getActionMasked()", "public int getPointerCount(){return ids.length;}public int getActionMasked()")
UI_STUBS["android/view/View.java"]=UI_STUBS["android/view/View.java"].replace(
    "public static final int VISIBLE", """public View(){}public View(Object owner){}
 public android.content.res.Resources getResources(){return new android.content.res.Resources();}
 public interface OnApplyWindowInsetsListener{WindowInsets onApplyWindowInsets(View view,WindowInsets insets);}
 public void setOnApplyWindowInsetsListener(OnApplyWindowInsetsListener listener){}
 public void setSystemGestureExclusionRects(java.util.List<android.graphics.Rect> areas){}
 public int invalidations;public void invalidate(){invalidations++;}protected void onDraw(android.graphics.Canvas canvas){}
 protected void onSizeChanged(int w,int h,int oldw,int oldh){}protected void onDetachedFromWindow(){}
 public boolean onTouchEvent(MotionEvent event){return false;}
 public static final int VISIBLE"""
).replace("return touch!=null&&touch.onTouch(this,event);", "return visibility==VISIBLE&&(touch!=null?touch.onTouch(this,event):onTouchEvent(event));"
).replace("public Object getParent(){return parent;}", "public ViewGroup getParent(){return (ViewGroup)parent;}")
UI_STUBS["android/view/ViewGroup.java"]=UI_STUBS["android/view/ViewGroup.java"].replace(
    "public void setMotionEventSplittingEnabled", "public void requestDisallowInterceptTouchEvent(boolean value){}public void setMotionEventSplittingEnabled"
).replace("public void removeView", "public void addView(View view,int index,LayoutParams params){addView(view,params);}public void removeView"
).replace("view.parent=this;view.setLayoutParams(params);", "view.parent=this;if(params.width==-1)view.width=width;if(params.height==-1)view.height=height;view.setLayoutParams(params);")


HARNESS = r"""package org.majiro.player;
import android.app.*;
import android.os.Bundle;
import android.view.*;
import android.widget.*;
import org.libsdl.app.SDLActivity;
import java.util.*;
public class TouchKeysTest {
 static int checks;
 static void check(boolean value,String why){checks++;if(!value)throw new AssertionError(why);}
 static void expect(String... events){
  check(SDLActivity.keyEvents.equals(Arrays.asList(events)),"edges "+SDLActivity.keyEvents+" expected "+Arrays.toString(events));
  SDLActivity.keyEvents.clear();
 }
 static void released(int... keys){
  ArrayList<String> want=new ArrayList<>(),actual=new ArrayList<>(SDLActivity.keyEvents);
  for(int key:keys)want.add("up:"+key);Collections.sort(want);Collections.sort(actual);
  check(actual.equals(want),"held keys release once "+actual);SDLActivity.keyEvents.clear();
 }
 static View find(View root,String label){
  if(label.equals(String.valueOf(root.getContentDescription()))||
     root instanceof TextView&&label.equals(((TextView)root).getText().toString()))return root;
  if(root instanceof ViewGroup)for(View child:((ViewGroup)root).children){View found=find(child,label);if(found!=null)return found;}
  return null;
 }
 static VirtualGamepadView panel(View root){
  if(root instanceof VirtualGamepadView)return (VirtualGamepadView)root;
  if(root instanceof ViewGroup)for(View child:((ViewGroup)root).children){VirtualGamepadView found=panel(child);if(found!=null)return found;}
  return null;
 }
 static void drawer(GameActivity game){
  View ball=find(game.content,"游戏设置，拖动可移动，点击展开");
  check(ball!=null,"settings handle exists");ball.performClick();
 }
 static void row(String title){View found=find(Dialog.latest.content,title);check(found!=null,"settings row "+title);found.performClick();}
 static GameActivity launch(){
  GameActivity game=new GameActivity();game.onCreate(new Bundle());game.onResume();game.onWindowFocusChanged(true);return game;
 }
 static TouchInputRouter.Control control(VirtualGamepadView pad,String id){
  for(TouchInputRouter.Control c:pad.router.controls)if(id.equals(c.id))return c;
  throw new AssertionError("missing control "+id);
 }
 static MotionEvent event(int action,int id,float x,float y){
  return new MotionEvent(action,0,new int[]{id},new float[]{x},new float[]{y});
 }
 static void touch(VirtualGamepadView pad,int action,int id,String name){
  TouchInputRouter.Control c=control(pad,name);
  check(pad.dispatchTouchEvent(event(action,id,c.x,c.y)),"touch consumed "+name);
 }
 static void position(VirtualGamepadView pad,int action,int id,float x,float y){
  check(pad.dispatchTouchEvent(event(action,id,x,y)),"position touch consumed");
 }
 static void configure(GameActivity game,String preset){
  game.getSharedPreferences("game-overlay",0).edit().putString("landscape-preset",preset).apply();
  panel(game.content).configure(preset,1,.55f,false);
 }
 public static void main(String[] args)throws Exception{
  GameActivity game=launch();check(panel(game.content)==null,"touch panel starts optional");
  drawer(game);row("显示触屏按键（PSP）");expect();
  VirtualGamepadView pad=panel(game.content);check(pad!=null,"real gamepad view attached");
  check(pad.router.controls.length==6,"default reader preset retains six controls");
  check(!pad.dispatchTouchEvent(event(0,100,640,200)),"empty canvas passes to SDL touch");
  int[] noopInvalidations=new int[3],prematureReleases=new int[2];
  touch(pad,0,81,"reader2");expect("down:51");
  int invalidations=pad.invalidations;
  for(int n=0;n<500;n++)pad.configure("reader_bar",1,.55f,false);
  noopInvalidations[0]=pad.invalidations-invalidations;prematureReleases[0]=SDLActivity.keyEvents.size();
  pad.releaseAll();SDLActivity.keyEvents.clear();
  touch(pad,0,82,"reader2");expect("down:51");
  View layer=game.content.children.get(0);invalidations=pad.invalidations;
  for(int n=0;n<500;n++)layer.layoutListener.onLayoutChange(layer,0,0,1280,720,0,0,1280,720);
  noopInvalidations[1]=pad.invalidations-invalidations;prematureReleases[1]=SDLActivity.keyEvents.size();
  pad.releaseAll();SDLActivity.keyEvents.clear();
  touch(pad,0,83,"reader2");expect("down:51");invalidations=pad.invalidations;
  for(int n=0;n<500;n++)touch(pad,2,83,"reader2");
  noopInvalidations[2]=pad.invalidations-invalidations;pad.releaseAll();SDLActivity.keyEvents.clear();
  System.out.println("Input optimization metrics: {\"events_per_case\":500,\"unchanged_config_invalidations\":"+noopInvalidations[0]+
   ",\"unchanged_layout_invalidations\":"+noopInvalidations[1]+",\"unchanged_move_invalidations\":"+noopInvalidations[2]+
   ",\"configure_premature_key_releases\":"+prematureReleases[0]+",\"layout_premature_key_releases\":"+prematureReleases[1]+"}");
  String[] reader={"reader0","reader1","reader2","reader3","reader4"};
  int[] readerKeys={47,67,51,52,29};
  for(int n=0;n<reader.length;n++){
   touch(pad,0,1,reader[n]);expect("down:"+readerKeys[n]);
   touch(pad,2,1,reader[n]);expect();touch(pad,1,1,reader[n]);expect("up:"+readerKeys[n]);
   touch(pad,0,2,reader[n]);touch(pad,3,2,reader[n]);expect("down:"+readerKeys[n],"up:"+readerKeys[n]);
   check(pad.router.activePointers()==0,"cancel clears pointer ownership");
  }
  touch(pad,0,1,"l");touch(pad,1,1,"l");expect("down:45");
  check((pad.router.rawHeld()&TouchInputRouter.L)!=0,"L remains latched after up");
  touch(pad,0,2,"l");touch(pad,1,2,"l");expect("up:45");
  touch(pad,0,1,"reader2");TouchInputRouter.Control r=control(pad,"reader2");
  position(pad,2,1,r.x-r.radius*2,r.y);expect("down:51","up:51");
  touch(pad,2,1,"reader2");touch(pad,1,1,"reader2");expect();

  configure(game,"psp_handheld");expect();
  String[] names={"triangle","circle","cross","square","r","select","start"};
  int[] keys={47,54,52,29,51,67,61};
  for(int n=0;n<names.length;n++){
   touch(pad,0,1,names[n]);expect("down:"+keys[n]);
   touch(pad,2,1,names[n]);expect();touch(pad,1,1,names[n]);expect("up:"+keys[n]);
   touch(pad,0,2,names[n]);touch(pad,3,2,names[n]);expect("down:"+keys[n],"up:"+keys[n]);
  }
  TouchInputRouter.Control d=control(pad,"dpad");
  float[][] offsets={{0,-.8f},{.8f,0},{0,.8f},{-.8f,0}};int[] dirs={19,22,20,21};
  for(int n=0;n<dirs.length;n++){
   position(pad,0,3,d.x+d.radius*offsets[n][0],d.y+d.radius*offsets[n][1]);expect("down:"+dirs[n]);
   position(pad,1,3,d.x+d.radius*offsets[n][0],d.y+d.radius*offsets[n][1]);expect("up:"+dirs[n]);
  }
  position(pad,0,3,d.x-d.radius*.6f,d.y-d.radius*.6f);expect("down:19","down:21");
  position(pad,2,3,d.x+d.radius*.8f,d.y);expect("up:19","up:21","down:22");
  position(pad,1,3,d.x,d.y);expect("up:22");
  touch(pad,0,11,"l");touch(pad,1,11,"l");expect("down:45");
  position(pad,0,12,d.x,d.y+d.radius*.8f);expect("down:20");
  check((pad.router.rawHeld()&(TouchInputRouter.L|TouchInputRouter.DOWN))==(TouchInputRouter.L|TouchInputRouter.DOWN),"latched L plus held Down");
  game.onWindowFocusChanged(false);released(45,20);check(pad.router.activePointers()==0&&pad.router.rawHeld()==0,"focus clears all contacts and latch");
  game.onWindowFocusChanged(true);position(pad,2,12,d.x,d.y+d.radius*.8f);position(pad,1,12,d.x,d.y);expect();

  TouchInputRouter.Control tri=control(pad,"triangle"),cross=control(pad,"cross");
  touch(pad,0,5,"triangle");
  pad.dispatchTouchEvent(new MotionEvent(5,1,new int[]{5,6},new float[]{tri.x,cross.x},new float[]{tri.y,cross.y}));
  expect("down:47","down:52");
  pad.dispatchTouchEvent(new MotionEvent(6,0,new int[]{5,6},new float[]{tri.x,cross.x},new float[]{tri.y,cross.y}));expect("up:47");
  touch(pad,1,6,"cross");expect("up:52");
  game.dispatchKeyEvent(new KeyEvent(0,51,7,257,0,0,false));touch(pad,0,1,"r");expect("down:51");
  touch(pad,1,1,"r");expect();game.dispatchKeyEvent(new KeyEvent(1,51,7,257,0,0,false));expect("up:51");
  touch(pad,0,1,"r");game.dispatchKeyEvent(new KeyEvent(0,51,7,257,0,0,false));expect("down:51");
  game.inputManager.listener.onInputDeviceRemoved(7);expect();touch(pad,1,1,"r");expect("up:51");

  touch(pad,0,1,"r");touch(pad,0,2,"triangle");expect("down:51","down:47");
  game.onPause();released(51,47);game.onResume();touch(pad,2,1,"r");touch(pad,1,1,"r");expect();
  touch(pad,0,1,"r");expect("down:51");drawer(game);expect("up:51");
  touch(pad,0,2,"r");touch(pad,1,2,"r");expect();row("返回游戏");
  touch(pad,0,1,"r");expect("down:51");drawer(game);expect("up:51");row("隐藏触屏按键");
  check(pad.getVisibility()==View.GONE&&pad.router.rawHeld()==0,"hiding releases controls");
  check(!pad.dispatchTouchEvent(event(0,1,r.x,r.y)),"hidden view cannot receive contacts");expect();
  drawer(game);row("显示触屏按键（PSP）");expect();
  configure(game,"canvas_only");check(pad.router.controls.length==0,"canvas-only creates no hit regions");
  check(!pad.dispatchTouchEvent(event(0,1,50,50)),"canvas-only passes all touch through");
  configure(game,"psp_handheld");
  pad.configure("psp_handheld",1,.55f,true);touch(pad,0,1,"circle");touch(pad,1,1,"circle");expect("down:52","up:52");
  pad.configure("psp_handheld",1,.55f,false);
  touch(pad,0,1,"r");touch(pad,0,2,"triangle");expect("down:51","down:47");game.requestExit();released(51,47);
  touch(pad,0,3,"r");touch(pad,1,3,"r");expect();AlertDialog.latest.cancel();
  touch(pad,0,4,"r");expect("down:51");game.requestExit();expect("up:51");
  AlertDialog.latest.confirm();touch(pad,0,5,"r");touch(pad,1,5,"r");expect();game.onDestroy();expect();
  check(game.content.children.isEmpty(),"overlay layer detached");
  check(GameBridge.keys==0&&GameBridge.commands==0,"held controls use SDL key ownership rather than one-shot bridge");
  check(GameTouchKeys.consume()==0,"touch holds do not leak into obsolete protocol");
  GameActivity restored=launch();VirtualGamepadView other=panel(restored.content);
  check(other!=null&&other.getVisibility()==View.VISIBLE,"panel preference restored");
  check(control(other,"r")!=null,"preset preference restored");
  touch(other,0,1,"r");expect("down:51");restored.onDestroy();expect("up:51");
  System.out.println("Touch controls checks: "+checks);
 }
}"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--java", type=Path, help="JDK home; default uses the project toolchain report")
    parser.add_argument("--sdk", type=Path, help="Android SDK root")
    parser.add_argument("--sdl-jar", type=Path, help="Existing SDL3 Java classes jar")
    parser.add_argument("--before", action="store_true", help="Run the identical workload against archived overlay sources before this optimization")
    args = parser.parse_args()
    stubs = stubs_from(ROOT / "scripts/analysis/test_android_exit_lifecycle.py")
    stubs.pop("org/majiro/player/ExitLifecycleTest.java")
    stubs.pop("org/majiro/player/GameSettingsOverlay.java")
    activity = stubs["android/app/Activity.java"]
    activity = activity.replace("public class Activity{", """public class Activity{
 public final android.widget.FrameLayout content=new android.widget.FrameLayout(this);
 public static final android.content.SharedPreferences preferences=new android.content.SharedPreferences();
 public android.content.SharedPreferences getSharedPreferences(String name,int mode){return preferences;}
 public android.content.res.Resources getResources(){return new android.content.res.Resources();}
 public void addContentView(android.view.View view,android.view.ViewGroup.LayoutParams params){content.addView(view,params);}
""")
    stubs["android/app/Activity.java"] = activity
    stubs["android/app/AlertDialog.java"] = stubs["android/app/AlertDialog.java"].replace(
        "public AlertDialog create(){return d;}",
        "public Builder setItems(String[] labels,android.content.DialogInterface.OnClickListener selected){return this;}public AlertDialog create(){return d;}public AlertDialog show(){d.show();return d;}")
    stubs["org/majiro/player/GameBridge.java"] = stubs["org/majiro/player/GameBridge.java"].replace(
        "public static void requestOriginalMenu()", """public static String translationMode(){return "original";}
 public static boolean applyTextMode(String mode){return true;}
 public static void requestOriginalMenu()""")
    stubs.update(UI_STUBS)
    stubs["org/majiro/player/TouchKeysTest.java"] = HARNESS
    folder = archive_dir("android_touch_keys")
    files = []
    for name, text in stubs.items():
        path = folder / "src" / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf8")
        files.append(path)
    production = [ROOT / "player/android/src/org/majiro/player" / name for name in (
        "GameActivity.java", "GameSettingsOverlay.java", "GameTouchKeys.java", "GameWindowCommands.java",
        "VirtualGamepadView.java", "TouchInputRouter.java")]
    if args.before:
        before_dir=ROOT/"archive/2026-12/20261203_render_followup/input_before"
        before_dir.mkdir(parents=True,exist_ok=True)
        for name in ("GameSettingsOverlay.java","VirtualGamepadView.java"):
            original=ROOT/"archive/2026-12/20261203_render_followup"/("20261203_"+name[:-5]+".before.java")
            target=before_dir/name;target.write_bytes(original.read_bytes())
        production=[before_dir/path.name if (before_dir/path.name).exists() else path for path in production]
    files.extend(production)
    tools = ({"java": str(args.java), "sdk": str(args.sdk)} if args.java and args.sdk else
             read_json(ROOT / "reports/android_toolchain.json"))
    java, sdk = Path(tools["java"]) / "bin", Path(tools["sdk"])
    classes = folder / "classes"
    results = {}

    def execute(name: str, command: list) -> None:
        completed = subprocess.run(list(map(str, command)), capture_output=True, timeout=45,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        (folder / (folder.name[:8] + "_" + name + ".txt")).write_bytes(completed.stdout + completed.stderr)
        if completed.returncode:
            raise RuntimeError(f"{name} failed; see {folder}")
        results[name] = completed.stdout.decode("utf8", errors="replace")

    execute("javac", [java / "javac.exe", "-encoding", "UTF-8", "-source", "8", "-target", "8", "-d", classes, *files])
    execute("jvm", [java / "java.exe", "-cp", classes, "org.majiro.player.TouchKeysTest"])
    # Check the same production files against real Android/SDL API signatures.
    sdk_stubs = [path for path in files[:-len(production)]
                 if path.parent.name == "player" and path.name not in ("Ui.java", "TouchKeysTest.java")]
    appearance = folder / "sdk_src/org/majiro/player/AppearanceSettings.java"
    appearance.parent.mkdir(parents=True, exist_ok=True)
    appearance.write_text("package org.majiro.player;class AppearanceSettings{static boolean isDark(android.content.Context owner){return false;}}", encoding="utf8")
    execute("android_api_javac", [
        java / "javac.exe", "-encoding", "UTF-8", "-source", "8", "-target", "8",
        "-bootclasspath", os.pathsep.join(map(str, (sdk / "platforms/android-36/android.jar",
            sdk / "build-tools/36.0.0/core-lambda-stubs.jar"))),
        "-classpath", args.sdl_jar or ROOT / "references/player/SDL3/classes.jar",
        "-d", folder / "sdk_classes", *production,
        ROOT / "player/android/src/org/majiro/player/Ui.java", *sdk_stubs, appearance,
    ])
    report = {
        "status": "passed", "timestamp": timestamp(),
        "comparison_side": "before" if args.before else "after",
        "optimization_metrics": __import__("json").loads(re.search(r"Input optimization metrics: (\{.*\})",results["jvm"])[1]),
        "jvm_checks": int(re.search(r"checks: (\d+)", results["jvm"])[1]),
        "android_sdk_api_compile": "passed", "new_jni_protocol": False,
        "scope": "Real GameActivity and GameSettingsOverlay UI handlers with deterministic multi-pointer events; targeted Android/SDL API compilation.",
        "touch_keys": ["Up", "Left", "Down", "Right", "PSP L latch", "PSP R", "Triangle", "Square", "Circle", "Cross", "Start", "Select"],
        "psp_combination": "Latched L+Down: independent pointer ownership; focus loss releases both",
        "presets": ["reader_bar", "psp_handheld", "canvas_only"],
        "release_cases": ["up", "cancel", "slide outside", "primary pointer up",
                          "hide", "focus loss", "pause", "drawer", "exit confirmation", "destroy"],
        "evidence": str(folder.relative_to(ROOT)), "device_accessed": False, "apk_built": False,
        "limitations": ["Real Android hit testing, multitouch delivery across overlay and SDL surface, button geometry and game pacing require unified tablet acceptance."],
    }
    write_json(ROOT / ("reports/android_touch_keys_before.json" if args.before else "reports/android_touch_keys_tests.json"), report)
    write_json(folder / (folder.name[:8] + "_android_touch_keys_tests.json"), report)
    for generated in folder.rglob("*.class"):
        generated.unlink()
    print(f"Touch controls: passed; {report['jvm_checks']} JVM checks; Android API compile passed; no APK")


if __name__ == "__main__":
    main()
