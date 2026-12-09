package org.majiro.player;

import android.content.Context;
import android.graphics.Typeface;
import android.os.Build;
import android.view.View;
import android.widget.TextView;
import java.io.File;

/** One immutable game font, with stable style identities for the glyph cache. */
final class PcFontTypography {
    final PcFontCodec codec=new PcFontCodec();
    private final Typeface[] styles=new Typeface[4];
    private final Typeface base;
    private final int weight;

    PcFontTypography(Context context,PcFontPatch patch,byte[] bytes)throws Exception{
        File file=MediaCache.materialize(context.getCacheDir(),"private-fonts",patch.file,bytes);
        base=Typeface.createFromFile(file);weight=patch.weight;
    }
    synchronized Typeface resolve(Typeface requested){
        int style=requested==null?Typeface.NORMAL:requested.getStyle();
        if(styles[style]==null){
            int actualWeight=(style&Typeface.BOLD)!=0?Math.max(700,weight):weight;
            styles[style]=Build.VERSION.SDK_INT>=28
                ?Typeface.create(base,actualWeight,(style&Typeface.ITALIC)!=0)
                :Typeface.create(base,(actualWeight>=600?Typeface.BOLD:Typeface.NORMAL)|(style&Typeface.ITALIC));
        }
        return styles[style];
    }
    void displayDialog(View view){
        displayLabel(view.findViewById(android.R.id.message));
        int title=view.getResources().getIdentifier("alertTitle","id","android");
        if(title!=0)displayLabel(view.findViewById(title));
    }
    private void displayLabel(View view){
        if(!(view instanceof TextView))return;
        TextView text=(TextView)view;
        try{text.setText(codec.display(text.getText().toString()));}
        catch(Exception error){throw new IllegalStateException("PC patch dialog text",error);}
        text.setTypeface(resolve(text.getTypeface()));
    }
}
