package org.majiro.player;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import java.nio.ByteBuffer;
import java.util.Locale;

/** Shared Android line layout and ALPHA_8 rasterization for both hosts. */
final class GlyphRasterizer {
    private GlyphRasterizer() {}

    static byte[] render(GlyphCache cache, Typeface face, boolean local, int height, int quality,
                         int[] steps, String message, boolean boxed) {
        GlyphCache.Key key = new GlyphCache.Key(face, local, height, quality, steps, message, boxed);
        byte[] cached = cache.get(key);
        if (cached != null) return cached;

        int half = boxed ? steps[0] : 0;
        int boxWidth = boxed ? steps[1] : 0;
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        paint.setTypeface(face);
        paint.setTextLocale(local ? Locale.SIMPLIFIED_CHINESE : Locale.JAPANESE);
        if (boxed && half == 0) paint.setTextSize(height);

        int count = boxed ? message.codePointCount(0, message.length()) : steps.length;
        String[] glyphs = new String[count];
        int[] xs = new int[count], ys = new int[count];
        int[] advances = boxed ? new int[count] : steps;
        int x = 0, y = 0, max = 0;
        for (int i = 0, offset = 0; i < count; ++i) {
            int cp = message.codePointAt(offset);
            int end = offset + Character.charCount(cp);
            glyphs[i] = message.substring(offset, end);
            offset = end;
            if (boxed) {
                advances[i] = half == 0
                    ? (int) Math.ceil(paint.measureText(glyphs[i]))
                    : (cp < 128 ? half : half * 2);
            }
            int advance = advances[i];
            if (advance < 0) throw new IllegalArgumentException("negative glyph advance");
            if ((long) x + advance > Integer.MAX_VALUE)
                throw new IllegalStateException("glyph raster memory limit");
            if (cp == '\n' || (boxed && boxWidth > 0 && x != 0 && x + advance > boxWidth)) {
                if ((long) y + 2L * height > Integer.MAX_VALUE)
                    throw new IllegalStateException("glyph raster memory limit");
                max = Math.max(max, x);
                x = 0;
                y += height;
                if (cp == '\n') { xs[i] = -1; continue; }
            }
            xs[i] = x;
            ys[i] = y;
            x += advance;
        }
        int width = Math.max(1, Math.max(max, x));
        int rows = y + height;
        if ((long) width * rows > (16 * 1024 * 1024) / (quality * quality))
            throw new IllegalStateException("glyph raster memory limit");

        Bitmap bitmap = Bitmap.createBitmap(width * quality, rows * quality, Bitmap.Config.ALPHA_8);
        byte[] result;
        try {
            Canvas canvas = new Canvas(bitmap);
            paint.setTextSize(height * quality);
            paint.setColor(Color.WHITE);
            GlyphCell cell = GlyphCell.measure(paint, glyphs, height * quality, quality);
            for (int i = 0; i < glyphs.length; ++i) {
                if (xs[i] < 0) continue;
                float measured = paint.measureText(glyphs[i]);
                canvas.save();
                canvas.translate(xs[i] * quality, ys[i] * quality + cell.baseline);
                canvas.scale(measured > 0 ? (advances[i] * quality) / measured : 1, cell.verticalScale);
                canvas.drawText(glyphs[i], 0, 0, paint);
                canvas.restore();
            }
            result = GlyphScratch.mask(width, rows);
            int stride = bitmap.getRowBytes();
            if (quality == 1 && stride == width) {
                bitmap.copyPixelsToBuffer(ByteBuffer.wrap(result));
            } else {
                ByteBuffer scratch = GlyphScratch.acquire(stride * rows * quality);
                bitmap.copyPixelsToBuffer(scratch);
                GlyphScratch.downsample(scratch.array(), stride, width, rows, quality, result);
            }
        } finally {
            bitmap.recycle();
        }
        cache.put(key, result);
        return result;
    }
}
