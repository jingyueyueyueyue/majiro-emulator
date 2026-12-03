package org.majiro.player;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Build;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import java.util.ArrayList;

/** One lightweight view owns all contacts; empty canvas remains direct touch. */
final class VirtualGamepadView extends View {
    private final GameActivity activity;
    final TouchInputRouter router=new TouchInputRouter();
    private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float density;
    private final int[] masks={1,8,0x10,0x20,0x40,0x80,0x100,0x200,0x1000,0x2000,0x4000,0x8000};
    private final int[] keys={KeyEvent.KEYCODE_DEL,KeyEvent.KEYCODE_TAB,KeyEvent.KEYCODE_DPAD_UP,
        KeyEvent.KEYCODE_DPAD_RIGHT,KeyEvent.KEYCODE_DPAD_DOWN,KeyEvent.KEYCODE_DPAD_LEFT,
        KeyEvent.KEYCODE_Q,KeyEvent.KEYCODE_W,KeyEvent.KEYCODE_S,KeyEvent.KEYCODE_Z,
        KeyEvent.KEYCODE_X,KeyEvent.KEYCODE_A};
    private int reported,leftInset,topInset,rightInset,bottomInset;
    private long downTime;
    private String preset="reader_bar";
    private float scale=1,opacity=.55f;
    private boolean layoutReady;
    VirtualGamepadView(GameActivity owner){
        super(owner);activity=owner;density=getResources().getDisplayMetrics().density;
        setFocusable(false);setContentDescription("PSP 触屏按键，L 点击锁定，再次点击释放");
        setOnApplyWindowInsetsListener((view,insets)->{
            if(leftInset==insets.getSystemWindowInsetLeft()&&topInset==insets.getSystemWindowInsetTop()&&
                    rightInset==insets.getSystemWindowInsetRight()&&bottomInset==insets.getSystemWindowInsetBottom())return insets;
            leftInset=insets.getSystemWindowInsetLeft();topInset=insets.getSystemWindowInsetTop();
            rightInset=insets.getSystemWindowInsetRight();bottomInset=insets.getSystemWindowInsetBottom();
            rebuild();return insets;
        });
    }
    void configure(String value,float size,float alpha,boolean swap){
        float nextScale=Math.max(.7f,Math.min(1.5f,size)),nextOpacity=Math.max(.15f,Math.min(.9f,alpha));
        boolean geometry=!preset.equals(value)||scale!=nextScale;
        boolean mapping=router.swapConfirmCancel!=swap,appearance=opacity!=nextOpacity;
        if(!geometry&&!mapping&&!appearance&&layoutReady)return;
        if(mapping&&!geometry)releaseAll();
        preset=value;scale=nextScale;opacity=nextOpacity;router.swapConfirmCancel=swap;
        if(geometry||!layoutReady)rebuild();else if(appearance)invalidate();
    }
    private float dp(float value){return value*density;}
    @Override protected void onSizeChanged(int w,int h,int oldw,int oldh){if(w!=oldw||h!=oldh)rebuild();}
    private void rebuild(){
        layoutReady=true;
        releaseAll();ArrayList<TouchInputRouter.Control> controls=new ArrayList<>();
        float radius=Math.max(dp(24),dp(25)*scale),gap=dp(7),l=leftInset+gap,r=getWidth()-rightInset-gap;
        float t=topInset+gap,b=getHeight()-bottomInset-gap;
        if(r-l<radius*4||b-t<radius*4){
            router.controls=new TouchInputRouter.Control[0];
            if(Build.VERSION.SDK_INT>=29)setSystemGestureExclusionRects(new ArrayList<Rect>());
            invalidate();return;
        }
        if("psp_handheld".equals(preset)){
            float d=radius*1.7f,cx=l+d,cy=b-d;
            controls.add(new TouchInputRouter.Control("dpad","+",0,TouchInputRouter.DPAD,cx,cy,d));
            float ax=r-radius*2.7f,ay=b-radius*2.7f,step=radius*1.7f;
            add(controls,"triangle","△",0x1000,ax,ay-step,radius);
            add(controls,"circle","○",0x2000,ax+step,ay,radius);
            add(controls,"cross","×",0x4000,ax,ay+step,radius);
            add(controls,"square","□",0x8000,ax-step,ay,radius);
            controls.add(new TouchInputRouter.Control("l","L",0x100,TouchInputRouter.LATCH,l+radius,t+radius,radius));
            add(controls,"r","R",0x200,r-radius,t+radius,radius);
            add(controls,"select","SEL",1,getWidth()/2f-radius*1.4f,b-radius,radius);
            add(controls,"start","START",8,getWidth()/2f+radius*1.4f,b-radius,radius);
        }else if(!"canvas_only".equals(preset)){
            String[] labels={"△","AUTO","R","×","□"};int[] bits={0x1000,1,0x200,0x4000,0x8000};
            // Keep all hit regions inside the safe viewport even on short screens.
            boolean narrowHeight=b-t<radius*10;
            float spacing=radius*2+Math.max(0,Math.min(gap,(b-t-radius*10)/4));
            float first=(t+b)/2-2*spacing;
            for(int i=0;i<bits.length;i++){
                float x=narrowHeight?r-radius-(i/3)*(radius*2+gap):r-radius;
                float y=narrowHeight?(t+b)/2+(i%3-1)*(radius*2+gap):first+i*spacing;
                add(controls,"reader"+i,labels[i],bits[i],x,y,radius);
            }
            controls.add(new TouchInputRouter.Control("l","L",0x100,TouchInputRouter.LATCH,l+radius,b-radius,radius));
        }
        router.controls=controls.toArray(new TouchInputRouter.Control[0]);
        if(Build.VERSION.SDK_INT>=29){
            ArrayList<Rect> exclusion=new ArrayList<>();
            for(TouchInputRouter.Control c:router.controls)if(c.x-c.radius<dp(56))
                exclusion.add(new Rect((int)(c.x-c.radius),(int)(c.y-c.radius),(int)(c.x+c.radius),(int)(c.y+c.radius)));
            setSystemGestureExclusionRects(exclusion);
        }
        invalidate();
    }
    private void add(ArrayList<TouchInputRouter.Control> list,String id,String label,int mask,float x,float y,float radius){
        list.add(new TouchInputRouter.Control(id,label,mask,TouchInputRouter.BUTTON,x,y,radius));
    }
    @Override protected void onDraw(Canvas canvas){
        super.onDraw(canvas);int held=router.rawHeld();
        for(TouchInputRouter.Control c:router.controls){
            boolean pressed=(held&c.mask)!=0||(c.kind==TouchInputRouter.DPAD&&(held&0xf0)!=0);
            paint.setColor(pressed?0xff76b8e3:0xff202a35);paint.setAlpha((int)(255*(pressed?.85f:opacity)));
            canvas.drawCircle(c.x,c.y,c.radius-dp(2),paint);
            paint.setColor(0xffffffff);paint.setAlpha(230);paint.setTextAlign(Paint.Align.CENTER);
            paint.setTextSize(dp(c.label.length()>3?10:17)*scale);
            canvas.drawText(c.label,c.x,c.y-(paint.ascent()+paint.descent())/2,paint);
        }
    }
    @Override public boolean onTouchEvent(MotionEvent event){
        int action=event.getActionMasked(),index=event.getActionIndex(),id=event.getPointerId(index);
        if(action==MotionEvent.ACTION_DOWN){
            if(!router.down(id,event.getX(index),event.getY(index)))return false;
            downTime=event.getDownTime();getParent().requestDisallowInterceptTouchEvent(true);
        }else if(action==MotionEvent.ACTION_POINTER_DOWN){router.down(id,event.getX(index),event.getY(index));
        }else if(action==MotionEvent.ACTION_MOVE){
            for(int n=0;n<event.getPointerCount();n++)router.move(event.getPointerId(n),event.getX(n),event.getY(n));
        }else if(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_POINTER_UP){router.up(id);
        }else if(action==MotionEvent.ACTION_CANCEL){releaseAll();return true;}
        publish();return true;
    }
    private void publish(){
        int held=router.held(),changed=held^reported;
        // Release first, so a D-pad slide cannot leave an obsolete direction held.
        for(int n=0;n<masks.length;n++)if((changed&masks[n])!=0&&(held&masks[n])==0)
            activity.sendTouchKey(keys[n],false,false,downTime);
        for(int n=0;n<masks.length;n++)if((changed&masks[n])!=0&&(held&masks[n])!=0)
            activity.sendTouchKey(keys[n],true,false,downTime);
        reported=held;if(changed!=0)invalidate();
    }
    void releaseAll(){
        boolean changed=reported!=0||router.rawHeld()!=0;
        router.cancel();
        for(int n=0;n<masks.length;n++)if((reported&masks[n])!=0)
            activity.sendTouchKey(keys[n],false,true,downTime);
        reported=0;if(changed)invalidate();
    }
    @Override protected void onDetachedFromWindow(){releaseAll();super.onDetachedFromWindow();}
}
