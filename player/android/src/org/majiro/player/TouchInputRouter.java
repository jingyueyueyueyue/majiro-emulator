package org.majiro.player;

import java.util.HashMap;
import java.util.Map;

/** Pure input state: each pointer owns one control until release or cancel. */
final class TouchInputRouter {
    static final int UP=0x10,RIGHT=0x20,DOWN=0x40,LEFT=0x80,L=0x100,R=0x200;
    static final int TRIANGLE=0x1000,CIRCLE=0x2000,CROSS=0x4000,SQUARE=0x8000;
    static final int SELECT=1,START=8;
    static final int BUTTON=0,DPAD=1,STICK=2,LATCH=3;
    static final class Control {
        final String id,label;
        final int mask,kind;
        final float x,y,radius;
        Control(String id,String label,int mask,int kind,float x,float y,float radius){
            this.id=id;this.label=label;this.mask=mask;this.kind=kind;
            this.x=x;this.y=y;this.radius=radius;
        }
        boolean contains(float px,float py,float expansion){
            float dx=px-x,dy=py-y;return dx*dx+dy*dy<=radius*radius*expansion*expansion;
        }
    }
    private static final class Contact {
        final Control control;
        int mask,x=128,y=128;
        boolean released;
        Contact(Control control){this.control=control;}
    }
    private final Map<Integer,Contact> pointers=new HashMap<>();
    private int latched;
    boolean swapConfirmCancel;
    Control[] controls=new Control[0];

    boolean down(int pointer,float x,float y){
        if(pointers.containsKey(pointer))return true;
        // Reverse order matches drawing order if a customized layout overlaps.
        for(int i=controls.length-1;i>=0;i--){
            Control control=controls[i];
            if(!control.contains(x,y,1))continue;
            Contact contact=new Contact(control);pointers.put(pointer,contact);
            if(control.kind==LATCH){latched^=control.mask;contact.released=true;}
            else update(contact,x,y);
            return true;
        }
        return false;
    }
    void move(int pointer,float x,float y){
        Contact contact=pointers.get(pointer);if(contact!=null)update(contact,x,y);
    }
    private void update(Contact contact,float x,float y){
        if(contact.released)return;
        Control control=contact.control;
        if(control.kind==BUTTON){
            // Sliding into a different function button never presses it.
            if(!control.contains(x,y,1.2f)){contact.mask=0;contact.released=true;}
            else contact.mask=control.mask;
            return;
        }
        float dx=(x-control.x)/control.radius,dy=(y-control.y)/control.radius;
        if(control.kind==STICK){
            double length=Math.max(1,Math.hypot(dx,dy));dx/=length;dy/=length;
            contact.x=Math.max(0,Math.min(255,Math.round(128+dx*127)));
            contact.y=Math.max(0,Math.min(255,Math.round(128+dy*127)));
        }
        contact.mask=0;
        if(dx<-.3f)contact.mask|=LEFT;if(dx>.3f)contact.mask|=RIGHT;
        if(dy<-.3f)contact.mask|=UP;if(dy>.3f)contact.mask|=DOWN;
    }
    void up(int pointer){pointers.remove(pointer);}
    void cancel(){pointers.clear();latched=0;}
    int rawHeld(){
        int result=latched;for(Contact contact:pointers.values())result|=contact.mask;
        return result;
    }
    int held(){
        int result=rawHeld();
        if(swapConfirmCancel){int confirm=result&CIRCLE,cancel=result&CROSS;
            result&=~(CIRCLE|CROSS);if(confirm!=0)result|=CROSS;if(cancel!=0)result|=CIRCLE;}
        return result;
    }
    int analogX(){for(Contact c:pointers.values())if(c.control.kind==STICK)return c.x;return 128;}
    int analogY(){for(Contact c:pointers.values())if(c.control.kind==STICK)return c.y;return 128;}
    int activePointers(){return pointers.size();}
}
