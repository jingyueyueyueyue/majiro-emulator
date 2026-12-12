"""Execute the production Java glyph boundary with deterministic font/raster stubs."""
from pathlib import Path
import json
import subprocess
import sys

from test_audio_preparation_cleanup import method
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"convert"))
from port_common import ROOT, archive_dir, read_json, sha256, timestamp, write_json


def run():
    production = ROOT/"player/android/src/org/majiro/player/GameBridge.java"
    host = production.read_text("utf8")
    renderer = production.with_name("GlyphRasterizer.java").read_text("utf8")
    body = "\n".join((method(host, "public static byte[] glyphMask("),
                      method(host, "public static int[] glyphs("),
                      "static " + method(renderer, "final class GlyphRasterizer")))
    native = (ROOT / "player/android/game_host.cpp").read_text("utf8")
    assert 'method("glyphMask", "(Ljava/lang/String;I[ILjava/lang/String;Z)[B")' in native
    folder = archive_dir("glyph_contract")
    source = r"""
package org.majiro.player;
import java.util.*;import java.io.*;import java.nio.*;
public class GameBridge{
 static int fontQualityMode=0;static Typeface customTypeface;static boolean patchTypefaceChecked;
 static int fileReads;static boolean fontPresent=true;
 static String mode="local";static String translationMode(){return mode;}
 static String displayPcFontText(String text){return text;}
 static Typeface resolvePcFontFace(Typeface face){return face;}
 static HashMap<String,Typeface> privateTypefaces=new HashMap<>();
 static GlyphCache glyphCache=new GlyphCache(32,8L*1024*1024);
 static class Context{File getCacheDir(){return new File(".");}}
 static Context context=new Context();
 static String key(String s){return s.toLowerCase();}
 static byte[] readFile(String s){fileReads++;return fontPresent?new byte[]{1}:null;}
 static class Typeface{
  static final int NORMAL=0;boolean custom;
  static Typeface create(String n,int s){return new Typeface();}
  static Typeface createFromFile(File f){Typeface t=new Typeface();t.custom=true;return t;}
 }
 static class PatchTypography{
  static Typeface apply(String s,Typeface t){return t;}
  static String family(String s){return s.substring(s.lastIndexOf(':')+1);}
 }
 static class OriginalTypefaces{
  static Typeface resolve(Context c,String f){return null;}
 }
 static class Paint{
  static final int ANTI_ALIAS_FLAG=1,SUBPIXEL_TEXT_FLAG=2;
  static int allocations;
  Typeface face;float size;Paint(int f){++allocations;}
  void setTypeface(Typeface t){face=t;}void setTextSize(float s){size=s;}
  void setTextLocale(Locale l){}
  float measureText(String s){return (face.custom?8:2)*(size/10f);}
  void setColor(int c){}
 }
 static class Color{static final int WHITE=-1;}
 static class Bitmap{
  static int allocations;static class Config{static final Config ARGB_8888=new Config();static final Config ALPHA_8=new Config();}
  static int recycled;
  int stride,rows;
  static Bitmap createBitmap(int w,int h,Config c){
   allocations++;Bitmap b=new Bitmap();b.stride=(w+3)&~3;b.rows=h;return b;
  }
  int getRowBytes(){return stride;}
  void copyPixelsToBuffer(ByteBuffer b){
   for(int y=0;y<rows;++y)for(int x=0;x<stride;++x)b.put((byte)(231+x*17+y*31));
  }
  void recycle(){++recycled;}
 }
 static class Canvas{
  static final StringBuilder drawn=new StringBuilder();
  static float left,top,scaleX,scaleY;
  Canvas(Bitmap b){drawn.setLength(0);}
  void save(){}void restore(){}
  void translate(float x,float y){left=x;top=y;}
  void scale(float x,float y){scaleX=x;scaleY=y;}
  void drawText(String s,float x,float y,Paint p){drawn.append(s);}
 }
 static class GlyphCell{
  static int[] measured;
  float baseline=8,verticalScale=.75f;
  static GlyphCell measure(Paint p,String[] c,int h,int q){
   if(p.size!=h)throw new AssertionError("cell measured at wrong raster size");
   measured=Arrays.stream(c).mapToInt(s->s.codePointAt(0)).toArray();return new GlyphCell();
  }
 }
 // METHOD
 static int checks;
 static void check(boolean b,String why){if(!b)throw new AssertionError(why);++checks;}
 static void pixels(int w,int h,int quality){
  fontQualityMode=quality==1?0:1;
  int[] steps={w};
  byte[] mask=glyphMask("face",h,steps,"A",false);
  check(mask.length==w*h+8,"packed mask length");
  int[] ints=glyphs("face",h,steps,"A",false);
  check(ints.length==w*h+2&&ints[0]==w&&ints[1]==h,"legacy dimensions");
  for(int y=0;y<h;y++)for(int x=0;x<w;x++){
   int sum=0;
   for(int yy=0;yy<quality;yy++)for(int xx=0;xx<quality;xx++)
    sum+=(231+(x*quality+xx)*17+(y*quality+yy)*31)&255;
   int samples=quality*quality,expected=(sum+samples/2)/samples;
   check(ints[2+y*w+x]==expected&&(mask[y*w+x]&255)==expected,"alpha byte, stride or rounding");
  }
  ints[2]=-1;
  check(glyphs("face",h,steps,"A",false)[2]>=0,"legacy caller corrupted cached alpha");
 }
 public static void main(String[]args){
  int[] first=glyphs("face",10,new int[]{0,10},"AA",true);
  check(first[0]==8&&first[1]==20,"first layout measured a different font");
  int paints=Paint.allocations,allocations=Bitmap.allocations;
  check(paints==1,"layout and raster should share one Paint");
  int[] second=glyphs("face",10,new int[]{0,10},"AA",true);
  check(Arrays.equals(first,second),"first frame differs from subsequent layout");
  byte[] packed=glyphMask("face",10,new int[]{0,10},"AA",true);
  check(packed==glyphMask("face",10,new int[]{0,10,50,-2},"AA",true),"destination alignment split cache");
  check(Paint.allocations==paints&&Bitmap.allocations==allocations,"cache hit allocated Paint or Bitmap");
  pixels(8,10,1);pixels(7,11,1);pixels(257,2,1);pixels(13,9,4);
  check(Bitmap.recycled==Bitmap.allocations,"miss leaked a bitmap");

  fontQualityMode=1;
  int[] scaled=glyphs("face",10,new int[]{0,10},"AA",true);
  check(scaled!=first&&scaled[0]==8&&scaled[1]==20&&Canvas.scaleX==1,
        "supersampling changed proportional wrapping or glyph scale");
  String text="A\uD83D\uDE00\nB";
  int[] steps={4,12,7,5},original=steps.clone();
  int[] line=glyphs("face",10,steps,text,false);
  check(line[0]==16&&line[1]==20&&Arrays.equals(steps,original),"explicit advances or newline changed");
  check(Arrays.equals(GlyphCell.measured,new int[]{'A',0x1F600,'\n','B'}),
        "whole-line measurement split a surrogate pair or dropped a newline");
  check(Canvas.drawn.toString().equals("A\uD83D\uDE00B")&&Canvas.left==0&&Canvas.top==48,
        "non-BMP text or newline placement changed");
  check(Canvas.scaleX==.625f&&Canvas.scaleY==.75f,"explicit advance or cell scale changed");
  int[] box={4,8,0,-1};
  int[] wrapped=glyphs("face",10,box,text,true);
  check(wrapped[0]==8&&wrapped[1]==30&&Arrays.equals(box,new int[]{4,8,0,-1}),
        "fixed-width non-BMP wrapping or box arguments changed");
  fontQualityMode=0;
  customTypeface=new Typeface();
  int[] changed=glyphs("face",10,new int[]{0,10},"AA",true);
  check(changed[0]==4&&changed!=first,"different resolved font reused stale glyphs");
  Typeface registered=new Typeface();registered.custom=true;privateTypefaces.put("private",registered);
  check(glyphs("style:private",10,new int[]{0,10},"AA",true)[0]==8,
        "style prefix hid registered private family");
  customTypeface=null;fontPresent=false;patchTypefaceChecked=false;fileReads=0;glyphCache.clear();
  glyphs("face",10,new int[]{10},"A",false);
  glyphs("face",10,new int[]{10},"B",false);
  check(fileReads==1,"absent patch font queried more than once");
  customTypeface=null;mode="original";fileReads=0;patchTypefaceChecked=false;glyphCache.clear();
  glyphs("face",10,new int[]{10},"A",false);
  check(fileReads==0,"original mode loaded a translation font");
  allocations=Bitmap.allocations;
  try{glyphs("face",10,new int[]{1},"AA",false);throw new AssertionError("short advances accepted");}
  catch(IllegalArgumentException expected){}
  check(Bitmap.allocations==allocations,"invalid advances allocated bitmap");
  try{glyphs("face",10,new int[]{Integer.MAX_VALUE,1},"AA",false);
      throw new AssertionError("overflowed advances accepted");}
  catch(IllegalStateException expected){}
  try{glyphs("face",10,new int[]{-1},"A",false);throw new AssertionError("negative advance accepted");}
  catch(IllegalArgumentException expected){}
  check(Bitmap.allocations==allocations,"invalid width allocated bitmap");
  fontQualityMode=1;
  try{glyphs("face",4096,new int[]{4096},"A",false);throw new AssertionError("supersample bound missing");}
  catch(IllegalStateException expected){}
  check(Bitmap.allocations==allocations,"oversized supersampling allocated bitmap");
  glyphCache.clear();check(glyphCache.bytes()==0&&glyphCache.size()==0,"cache reset");
  System.out.println("{\"status\":\"passed\",\"checks\":"+checks+"}");
 }
}
"""
    file = folder/"GameBridge.java"
    file.write_text(source.replace("// METHOD", body), encoding="utf8")
    java = Path(read_json(ROOT/"reports/android_toolchain.json")["java"])/"bin"
    for index, command in enumerate((
        [str(java/"javac.exe"), "-encoding", "UTF-8", "-d", str(folder), str(file),
         str(ROOT/"player/android/src/org/majiro/player/MediaCache.java"),
         str(ROOT/"player/android/src/org/majiro/player/GlyphCache.java"),
         str(ROOT/"player/android/src/org/majiro/player/GlyphScratch.java")],
        [str(java/"java.exe"), "-cp", str(folder), "org.majiro.player.GameBridge"],
    )):
        result = subprocess.run(command, cwd=folder, capture_output=True, timeout=30)
        (folder/f"{folder.name[:8]}_{index}.txt").write_bytes(result.stdout+result.stderr)
        assert result.returncode == 0, result.stderr.decode("utf8", errors="replace")
    report = json.loads(result.stdout)
    report.update(timestamp=timestamp(), source_sha256=sha256(production), device_accessed=False,
                  cache_sha256=sha256(ROOT/"player/android/src/org/majiro/player/GlyphCache.java"),
                  rasterizer_sha256=sha256(production.with_name("GlyphRasterizer.java")),
                  scope="production host, rasterizer and byte masks with deterministic font/bitmap stubs")
    write_json(folder/"report.json", report)
    write_json(ROOT/"reports/emulator_glyph_contract.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    run()
