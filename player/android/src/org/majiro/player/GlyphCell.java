package org.majiro.player;

import android.graphics.Paint;
import android.graphics.Rect;

/** Keep every measured glyph inside the source engine's fixed-height text cell. */
final class GlyphCell {
    private static final String[] REFERENCE = {"\u56fd", "H", "g"};
    final float baseline, verticalScale;

    private GlyphCell(float baseline, float verticalScale) {
        this.baseline=baseline;
        this.verticalScale=verticalScale;
    }

    static GlyphCell measure(Paint paint,int[] codepoints,int cellHeight,int quality) {
        String[] glyphs = new String[codepoints.length];
        for (int i = 0; i < glyphs.length; ++i)
            glyphs[i] = new String(Character.toChars(codepoints[i]));
        return measure(paint, glyphs, cellHeight, quality);
    }

    static GlyphCell measure(Paint paint,String[] glyphs,int cellHeight,int quality) {
        Rect bounds=new Rect();
        int top=0,bottom=0;
        // Stable reference bounds keep punctuation and short chunks aligned
        // with the surrounding CJK/Latin dialogue in the same font.
        for(int pass=0;pass<2;++pass){
            for(String glyph : pass == 0 ? REFERENCE : glyphs){
                if(glyph.equals("\n")||glyph.equals("\r"))continue;
                paint.getTextBounds(glyph,0,glyph.length(),bounds);
                top=Math.min(top,bounds.top);bottom=Math.max(bottom,bounds.bottom);
            }
        }
        int ink=Math.max(1,bottom-top);
        float guard=Math.max(1f,quality*.5f);
        float scale=Math.min(1f,Math.max(1f,cellHeight-2*guard)/ink);
        float baseline=(cellHeight-ink*scale)*.5f-top*scale;
        return new GlyphCell(baseline,scale);
    }
}
