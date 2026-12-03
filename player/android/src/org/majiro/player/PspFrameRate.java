package org.majiro.player;

import android.os.Build;
import android.view.Surface;
import org.libsdl.app.SDLActivity;

/** Display-mode preference only; the game's clock and present receipt pace frames. */
final class PspFrameRate {
    static final float SOURCE_HZ=60000f/1001f;
    private static boolean requested,foreground=true;
    private PspFrameRate() {}
    static synchronized void request(boolean enabled) {
        boolean previous=requested;
        requested=enabled;
        if(enabled||previous)apply(enabled&&foreground?SOURCE_HZ:0f);
    }
    static synchronized void foreground(boolean active) {
        foreground=active;
        if(requested)apply(active?SOURCE_HZ:0f);
    }
    static synchronized void close() {
        request(false);
        foreground=true;
    }
    private static void apply(float rate) {
        if(Build.VERSION.SDK_INT<30)return;
        try {
            Surface surface=SDLActivity.getNativeSurface();
            if(surface!=null&&surface.isValid())
                surface.setFrameRate(rate,Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
        } catch(RuntimeException|LinkageError unavailable) {
            // A preference rejected during surface replacement is retried on resume/expose.
        }
    }
}
