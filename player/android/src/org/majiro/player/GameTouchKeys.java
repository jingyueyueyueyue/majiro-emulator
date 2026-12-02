package org.majiro.player;

import java.util.concurrent.atomic.AtomicInteger;

/** Legacy one-shot PC edges from drawer actions. Never a held PSP sample.
 * Held touch controls use GameActivity.sendTouchKey down/up with pointer-owned
 * release/cancel in GameSettingsOverlay, then the real SDL keyboard state.
 */
final class GameTouchKeys {
    private static final int[] KEYS={13,27,37,38,39,40,33,34};
    private static final AtomicInteger pending=new AtomicInteger();

    private GameTouchKeys(){}

    static void request(int key){
        for(int i=0;i<KEYS.length;i++){
            if(KEYS[i]==key){
                final int mask=1<<i;
                pending.getAndUpdate(value->value|mask);
                return;
            }
        }
        throw new IllegalArgumentException("Unsupported touchscreen game key: "+key);
    }

    static int consume(){return pending.getAndSet(0);}
    static void reset(){pending.set(0);}
}
