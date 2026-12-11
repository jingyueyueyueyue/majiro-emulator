package org.majiro.player;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.content.ContentResolver;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.system.Os;
import android.system.OsConstants;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.Charset;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import tv.danmaku.ijk.media.player.IjkMediaPlayer;
import tv.danmaku.ijk.media.player.IMediaPlayer;

/** Android I/O boundaries. No game logic is implemented in the Activity. */
public final class GameBridge {
    private static Context context;
    private static Uri tree;
    private static boolean fileMode;
    private static File fileRoot;
    private static String rootId;
    private static String sourceIdentity;
    private static String textIdentity;
    private static PatchManifest patchManifest;
    private static PcFontTypography pcFont;
    private static volatile String launchTextMode;
    private static volatile String launchFailure;
    private static final java.util.concurrent.atomic.AtomicInteger gameButtons=
        new java.util.concurrent.atomic.AtomicInteger();
    private static File gameFiles;
    private static SaveMigration saveMigration;
    private static SaveObjectCatalog saveObjectCatalog;
    private static PspSavedataStore pspSavedata;
    private static String legacySaveIdentity;
    private static volatile String mediaError;
    private static final java.util.concurrent.atomic.AtomicInteger mediaErrorSequence=
        new java.util.concurrent.atomic.AtomicInteger();
    private static final HashMap<String, HashMap<String, String>> directories =
        new HashMap<String, HashMap<String, String>>();
    private static final HashMap<String,String> duplicateArchives = new HashMap<String,String>();
    private static final HashMap<String, MediaPlayer> players = new HashMap<String, MediaPlayer>();
    private static final HashMap<String, MediaPlayer> nextPlayers = new HashMap<String, MediaPlayer>();
    private static final java.util.HashSet<String> loadedPrivateFonts = new java.util.HashSet<>();
    private static final HashMap<String, Boolean> audioCompletion = new HashMap<String, Boolean>();
    private static final HashMap<String, AudioRequest> audioRequests = new HashMap<String, AudioRequest>();
    private static volatile boolean audioDirectSources = true;
    private static final java.util.concurrent.ScheduledExecutorService audioFadeExecutor =
        java.util.concurrent.Executors.newSingleThreadScheduledExecutor(runnable -> {
            Thread thread = new Thread(runnable, "majiro-audio-fades");
            thread.setDaemon(true);
            return thread;
        });
    private static final AudioLifecycle<MediaPlayer> audioLifecycle =
        new AudioLifecycle<MediaPlayer>(players, new AudioLifecycle.Transport<MediaPlayer>() {
            @Override public boolean playing(MediaPlayer player) { return player.isPlaying(); }
            @Override public boolean pause(MediaPlayer player) {
                try {
                    if (!player.isPlaying()) return false;
                    player.pause(); return true;
                } catch (IllegalStateException error) {
                    try { if (!player.isPlaying()) return false; }
                    catch (IllegalStateException invalid) { /* Preserve the source failure below. */ }
                    throw error;
                }
            }
            @Override public void start(MediaPlayer player) { player.start(); }
        });
    private static IjkMediaPlayer video;
    private static boolean videoPaused;
    private static SurfaceView videoSurface;
    private static volatile int movieState;
    private static int movieVolume = 1000;
    private static Typeface customTypeface;
    private static boolean patchTypefaceChecked;
    private static volatile int fontQualityMode=1;
    private static final HashMap<String, Typeface> privateTypefaces = new HashMap<String, Typeface>();
    private static final HashMap<String,Long> movieDurations = new HashMap<String,Long>();
    private static volatile GlyphCache glyphCache=new GlyphCache(32,8L*1024*1024);
    private static String fontNameFilter = "";
    private static android.content.ClipboardManager clipboard;
    private static volatile boolean clipboardChanged;
    private static android.content.ClipboardManager.OnPrimaryClipChangedListener clipboardListener;
    private static final ModalDialogState modalDialogs = new ModalDialogState();
    private static AlertDialog activeDialog;
    private static ModalDialogState.Request activeDialogRequest;

    public static void open(Activity activity, String uri) throws Exception {
        open(activity,uri,null);
    }
    public static void open(Activity activity,String uri,String documentRoot) throws Exception {
        final long openBegan=android.os.SystemClock.elapsedRealtime();
        launchFailure=null;
        DiagnosticLog.initialize(activity);
        context = activity;
        configureGlyphCache();
        tree = Uri.parse(uri);
        fileMode="file".equals(tree.getScheme());
        if(fileMode) {
            fileRoot=new File(tree.getPath()).getCanonicalFile();
            if(!fileRoot.isDirectory()||!fileRoot.canRead())
                throw new SecurityException("game folder is not readable");
            rootId=fileRoot.getAbsolutePath();
        } else {
            fileRoot=null;
            String grantedRoot=DocumentsContract.getTreeDocumentId(tree);
            rootId=documentRoot==null||documentRoot.length()==0?grantedRoot:documentRoot;
            if(!rootId.equals(grantedRoot)) {
                boolean child=rootId.startsWith(grantedRoot+"/");
                if(!child)try {
                    child=DocumentsContract.isChildDocument(activity.getContentResolver(),
                        DocumentsContract.buildDocumentUriUsingTree(tree,grantedRoot),
                        DocumentsContract.buildDocumentUriUsingTree(tree,rootId));
                }catch(UnsupportedOperationException ignored){}
                if(!child)throw new SecurityException("game root is outside the selected folder");
            }
        }
        directories.clear();
        duplicateArchives.clear();
        gameButtons.set(0);
        GameWindowCommands.reset();
        GameTouchKeys.reset();
        patchManifest=null;pcFont=null;textIdentity=null;legacySaveIdentity=null;
        launchTextMode=TranslationSettings.load(activity).mode;
        audioDirectSources=activity.getSharedPreferences("media",0).getBoolean("direct_audio",true);
        if((activity.getApplicationInfo().flags&android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE)!=0) {
            String requestedMode=activity.getIntent().getStringExtra("diagnostic_mode");
            if("original".equals(requestedMode)||"local".equals(requestedMode))launchTextMode=requestedMode;
        }
        final String requestedTextMode=launchTextMode;
        if("auto".equals(launchTextMode)||"local".equals(launchTextMode)){
            PatchManifest candidate=patches();
            launchTextMode=TextMode.resolve(requestedTextMode,candidate,new TextMode.Resources(){
                @Override public boolean file(String path) throws Exception{return resolve(path)!=null;}
                @Override public boolean populated(String path) throws Exception {
                    Uri directory=resolve(path);
                    return directory!=null&&!children(documentId(directory)).isEmpty();
                }
            });
            if(!"local".equals(launchTextMode))patchManifest=null;
        }
        setMediaError(null);
        movieState = 0;
        customTypeface = null;
        patchTypefaceChecked = false;
        privateTypefaces.clear();
        loadedPrivateFonts.clear();
        OriginalTypefaces.reset();
        glyphCache.clear();
        movieDurations.clear();
        fontNameFilter = "";
        if(clipboard!=null&&clipboardListener!=null)clipboard.removePrimaryClipChangedListener(clipboardListener);
        clipboard=(android.content.ClipboardManager)activity.getSystemService(Context.CLIPBOARD_SERVICE);
        clipboardChanged=false;
        clipboardListener=new android.content.ClipboardManager.OnPrimaryClipChangedListener(){
            @Override public void onPrimaryClipChanged(){clipboardChanged=true;}
        };
        clipboard.addPrimaryClipChangedListener(clipboardListener);
        modalDialogs.reset();
        // Re-adding the same game through another parent grant keeps its saves.
        String stable=(fileMode?fileRoot.getAbsolutePath():tree.getAuthority())+"\n"+rootId;
        android.content.SharedPreferences locations=context.getSharedPreferences("game-save-roots",0);
        String stableKey=hex(MessageDigest.getInstance("SHA-256").digest(stable.getBytes(StandardCharsets.UTF_8))).substring(0,24);
        String identity=locations.getString(stableKey,null);
        sourceIdentity=locations.getString(stableKey+"-source",stable);
        if(identity==null) {
            ArrayList<String> candidates=new ArrayList<String>();
            candidates.add(fileMode?tree.toString():(rootId.equals(DocumentsContract.getTreeDocumentId(tree))?uri:uri+"\n"+rootId));
            if(!fileMode)for(android.content.UriPermission grant:context.getContentResolver().getPersistedUriPermissions()) {
                Uri previous=grant.getUri();
                try {
                    if(tree.getAuthority().equals(previous.getAuthority())&&rootId.equals(DocumentsContract.getTreeDocumentId(previous)))
                        candidates.add(previous.toString());
                }catch(IllegalArgumentException ignored){}
            }
            identity=stableKey;
            for(String candidate:candidates) {
                String legacy=hex(MessageDigest.getInstance("SHA-256").digest(candidate.getBytes(StandardCharsets.UTF_8))).substring(0,24);
                if(new File(context.getFilesDir(),"games/"+legacy).isDirectory()){
                    identity=legacy;sourceIdentity=candidate;break;
                }
            }
            if(!locations.edit().putString(stableKey,identity).putString(stableKey+"-source",sourceIdentity).commit())
                throw new IllegalStateException("save identity");
        }
        String textMode=launchTextMode;
        // Existing development saves used the local translation. Original and
        // online text execute the same Japanese scripts and share their own root.
        String savePrefix="games/";
        if((activity.getApplicationInfo().flags&android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE)!=0) {
            String namespace=activity.getIntent().getStringExtra("diagnostic_save_namespace");
            if(namespace!=null) {
                if(!namespace.matches("test-[A-Za-z0-9_-]{1,100}"))
                    throw new IllegalArgumentException("invalid diagnostic save namespace");
                savePrefix="diagnostic-saves/"+namespace+"/games/";
            }
        }
        gameFiles = new File(context.getFilesDir(), savePrefix + identity+(textMode.equals("local")?"":"/original"));
        if (!gameFiles.isDirectory() && !gameFiles.mkdirs()) throw new IllegalStateException("save directory");
        File companion=new File(context.getFilesDir(),savePrefix+identity+(textMode.equals("local")?"/original":""));
        saveMigration=new SaveMigration(gameFiles,companion);
        if(saveObjectCatalog!=null)saveObjectCatalog.close();
        saveObjectCatalog=new SaveObjectCatalog(gameFiles);
        HashMap<String,String> saveTitles=new HashMap<>();
        for(GameLibrary.Entry entry:new GameLibrary(context).all()){
            String key=entry.id.length()>=24?entry.id.substring(0,24):entry.id;
            saveTitles.put(locations.getString(key,key),entry.title);
        }
        pspSavedata=new PspSavedataStore(new File(context.getFilesDir(),savePrefix),gameFiles,saveTitles);
        DiagnosticLog.write("game","source="+tree+" root="+rootId+" storage="+identity+" requested="+requestedTextMode+" text="+textMode);
        DiagnosticLog.write("runtime","startup phase=java_open elapsed_ms="+
            (android.os.SystemClock.elapsedRealtime()-openBegan));
    }
    public static void debugLog(String message){DiagnosticLog.write("runtime",message);}
    public static void launchFailed(Exception error){
        launchFailure="The selected text resources could not be opened.\n"+error.getMessage()+
            "\nRestore the complete declared patch, or choose Original with the original game resources. Reopen the game after fixing the files.";
        DiagnosticLog.failure("text-resources",error);
    }
    public static void requireReady(){
        if(launchFailure!=null)throw new IllegalStateException(launchFailure);
    }
    public static String sourceIdentity(){return sourceIdentity;}
    public static void textIdentity(String identity){
        if(identity==null||!identity.matches("[0-9a-f]{64}"))throw new IllegalArgumentException("invalid text identity");
        if(textIdentity!=null&&!textIdentity.equals(identity))throw new IllegalStateException("text identity requires restart");
        textIdentity=identity;
    }
    public static String translationMode(){return launchTextMode!=null?launchTextMode:TranslationSettings.load(context).mode;}
    private static native void nativeWake(boolean displayFrame);
    private static final java.util.concurrent.atomic.AtomicBoolean animationFramePending =
        new java.util.concurrent.atomic.AtomicBoolean();
    private static final android.os.Handler animationLooper =
        new android.os.Handler(android.os.Looper.getMainLooper());
    private static void wakeGame() {
        try { nativeWake(false); }
        catch (UnsatisfiedLinkError starting) { /* The SDL game library is still loading. */ }
    }
    public static void requestAnimationFrame() {
        if (!animationFramePending.compareAndSet(false, true)) return;
        if (!animationLooper.post(() -> android.view.Choreographer.getInstance().postFrameCallback(time -> {
            animationFramePending.set(false);
            nativeWake(true);
        }))) animationFramePending.set(false);
    }
    public static void requestOriginalMenu(){gameButtons.getAndUpdate(value->value|2);wakeGame();}
    // Internal host request; native removes this bit before game input.
    public static void requestPresentationRedraw(){gameButtons.getAndUpdate(value->value|(1<<10));wakeGame();}
    public static int consumeGameButtons(){return gameButtons.getAndSet(0);}
    public static void requestGameKey(int key){GameTouchKeys.request(key);wakeGame();}
    public static int consumeGameKeys(){return GameTouchKeys.consume();}
    public static void requestWindowMenu(int command){
        GameWindowCommands.request(command);
        wakeGame();
    }
    public static int consumeWindowMenu(){return GameWindowCommands.consume();}
    /** Pack the independent host queues so native polls them with one JNI call. */
    public static long pollHost() {
        long buttons=gameButtons.getAndSet(0)&0xffffL;
        long keys=GameTouchKeys.consume()&0xffffL;
        long menu=GameWindowCommands.consume()&0xffffL;
        long error=mediaErrorSequence.get()&0xffffL;
        return buttons|(keys<<16)|(menu<<32)|(error<<48);
    }
    public static void reportWindowMenuResult(String result){
        if("queued".equals(result))return;
        Context current=context;
        if(current instanceof Activity)((Activity)current).runOnUiThread(()->{
            if(!((Activity)current).isFinishing())
                android.widget.Toast.makeText(current,"当前页面暂时无法打开这个游戏菜单",
                    android.widget.Toast.LENGTH_SHORT).show();
        });
    }
    public static boolean applyTextMode(String requested){
        if(!TranslationModePolicy.canApply(translationMode(),requested))return false;
        launchTextMode=requested;
        TranslationService.call(context,"clear","");
        DiagnosticLog.write("translation","live text mode="+requested);
        return true;
    }
    public static String translation(String action,String payload){return TranslationService.call(context,action,payload);}
    public static void cancelPendingMedia(){MovieTextures.stop();}
    private static PatchManifest patches() throws Exception {
        if(patchManifest!=null)return patchManifest;
        String text=null;
        final boolean inspectLocal="local".equals(launchTextMode)||"auto".equals(launchTextMode);
        {
            Uri uri=resolve("patches/manifest.json");
            if(uri!=null)try(InputStream input=openInput(uri)){
                if(input==null)throw new IllegalStateException("cannot read patch manifest");
                ByteArrayOutputStream out=new ByteArrayOutputStream();byte[] block=new byte[4096];int count;
                while((count=input.read(block))!=-1){
                    if(out.size()+count>65536)throw new IllegalArgumentException("patch manifest byte limit");
                    out.write(block,0,count);
                }
                text=StandardCharsets.UTF_8.newDecoder()
                    .onMalformedInput(java.nio.charset.CodingErrorAction.REPORT)
                    .onUnmappableCharacter(java.nio.charset.CodingErrorAction.REPORT)
                    .decode(java.nio.ByteBuffer.wrap(out.toByteArray())).toString();
            }
        }
        patchManifest=PatchManifest.parse(text,inspectLocal);
        if(text==null){
            PcFontPatch candidate=PcFontPatch.parse(readRootFile("hook.ini"));
            if(candidate!=null){
                if(!inspectLocal)throw new IllegalArgumentException(
                    "This folder contains a PC font patch. Select Auto or Local; Original/Online require original game files.");
                // An undeclared simulator overlay must not be silently displaced.
                TextMode.resolve("auto",patchManifest,new TextMode.Resources(){
                    @Override public boolean file(String path)throws Exception{return resolve(path)!=null;}
                    @Override public boolean populated(String path)throws Exception{
                        Uri directory=resolve(path);
                        return directory!=null&&!children(documentId(directory)).isEmpty();
                    }
                });
                byte[] font=readRootFile(candidate.file);
                String configuration=candidate.configuration(font);
                pcFont=new PcFontTypography(context,candidate,font);
                patchManifest=PatchManifest.pcFont(configuration);
                DiagnosticLog.write("text","PC FONTCHANGER CP932: "+candidate.file);
            }
        }
        return patchManifest;
    }
    private static byte[] readRootFile(String name)throws Exception{
        Uri uri=resolve(name);
        if(uri==null)return null;
        try(InputStream input=openInput(uri)){
            if(input==null)throw new IllegalStateException("Cannot read PC font patch file: "+name);
            return readBounded(input);
        }
    }
    private static String displayPcFontText(String text){
        if(pcFont==null)return text;
        try{return pcFont.codec.display(text);}
        catch(Exception error){throw new IllegalStateException("PC patch display text",error);}
    }
    private static Typeface resolvePcFontFace(Typeface requested){
        return pcFont==null?requested:pcFont.resolve(requested);
    }
    public static String patchConfiguration() throws Exception{return patches().configuration();}
    public static String[] patchLayers() throws Exception{return patches().layerRows();}
    public static String archiveScope(String name)throws Exception{
        return patches().archiveScope(key(name),"local".equals(translationMode()));
    }
    public static String[] patchResourceNames()throws Exception{
        ArrayList<String> rows=new ArrayList<String>();
        for(PatchManifest.Layer layer:patches().layers){
            Uri directory=resolve(layer.directory);
            if(directory==null)throw new IllegalArgumentException("declared script layer disappeared");
            for(String name:children(documentId(directory)).keySet()){
                if(name.matches(".*\\.(mjo|cfg|env|txt)"))rows.add(layer.directory+"\t"+name);
            }
        }
        return rows.toArray(new String[rows.size()]);
    }

    private static String key(String text) {
        return text.replace('\\', '/').toLowerCase(Locale.ROOT);
    }

    private static String documentId(Uri uri) {
        return fileMode ? new File(uri.getPath()).getAbsolutePath() : DocumentsContract.getDocumentId(uri);
    }

    private static InputStream openInput(Uri uri) throws Exception {
        return fileMode
            ? new FileInputStream(new File(uri.getPath()))
            : context.getContentResolver().openInputStream(uri);
    }

    private static ParcelFileDescriptor openDescriptor(Uri uri) throws Exception {
        return fileMode
            ? ParcelFileDescriptor.open(new File(uri.getPath()), ParcelFileDescriptor.MODE_READ_ONLY)
            : context.getContentResolver().openFileDescriptor(uri, "r");
    }

    private static HashMap<String, String> children(String id) throws Exception {
        if (directories.containsKey(id)) return directories.get(id);
        HashMap<String, String> values = new HashMap<String, String>();
        if (fileMode) {
            File directory = new File(id).getCanonicalFile();
            if (!directory.isDirectory()) throw new IllegalStateException("cannot enumerate game directory");
            File[] entries = directory.listFiles();
            if (entries == null) throw new IllegalStateException("cannot enumerate game directory");
            for (File entry : entries) values.put(key(entry.getName()), entry.getCanonicalPath());
            directories.put(id, values);
            return values;
        }
        Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        try (Cursor cursor = context.getContentResolver().query(uri, new String[] {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (cursor == null) throw new IllegalStateException("cannot enumerate document directory");
            while (cursor.moveToNext()) values.put(key(cursor.getString(1)), cursor.getString(0));
        }
        directories.put(id, values);
        return values;
    }

    private static Uri resolve(String path) throws Exception {
        if (fileMode) {
            File current = new File(fileRoot, path.replace('\\', '/')).getCanonicalFile();
            String root = fileRoot.getCanonicalPath();
            if (!current.getPath().equals(root) &&
                    !current.getPath().startsWith(root + File.separator)) {
                throw new SecurityException("parent file path");
            }
            return current.exists() ? Uri.fromFile(current) : null;
        }
        String current = rootId;
        for (String component : path.replace('\\', '/').split("/")) {
            if (component.length() == 0 || component.equals(".")) continue;
            if (component.equals("..")) throw new SecurityException("parent document path");
            current = children(current).get(key(component));
            if (current == null) return null;
        }
        return DocumentsContract.buildDocumentUriUsingTree(tree, current);
    }

    public static String[] archives() throws Exception {
        ArrayList<String> rows = new ArrayList<String>();
        PatchManifest patch=patches();
        patch.validateIsolation(new TextMode.Resources(){
            @Override public boolean file(String path)throws Exception{return resolve(path)!=null;}
            @Override public boolean populated(String path){return false;}
        });
        ArrayList<String> paths=new ArrayList<String>(patch.archives);
        java.util.HashSet<String> imageOnly=new java.util.HashSet<String>();
        for(String name:"local".equals(translationMode())?patch.imageArchives:patch.sharedImageArchives){
            if(!paths.contains(name))paths.add(name);
            imageOnly.add(name);
        }
        ArrayList<String> localArchives=new ArrayList<String>(patch.localArchives);
        for(String name:patch.imageArchives)if(!localArchives.contains(name))localArchives.add(name);
        if(!patch.explicit){
            Uri overlay=resolve("patches/local/archives");
            ArrayList<String> names=new ArrayList<String>();
            if(overlay!=null)for(String name:children(documentId(overlay)).keySet())
                if(name.endsWith(".arc"))names.add("patches/local/archives/"+name);
            java.util.Collections.sort(names,java.util.Collections.reverseOrder());
            localArchives.addAll(names);
            if(patch.legacy)paths.addAll(names);
        }
        ArrayList<String> base=new ArrayList<String>(children(rootId).keySet());
        java.util.Collections.sort(base,java.util.Collections.reverseOrder());
        // Reconstruct 0.1's identity from its original registration order.
        // Duplicate isolation changed which sources are opened in 0.2.
        ArrayList<String> legacyPaths=new ArrayList<String>(patch.archives);
        java.util.HashSet<String> legacyImages=new java.util.HashSet<String>();
        for(String name:patch.imageArchives)if(!legacyPaths.contains(name)){
            legacyPaths.add(name);legacyImages.add(name);
        }
        legacyPaths.addAll(base);
        legacySaveIdentity=SaveMigration.legacyIdentity(sourceIdentity,legacyPaths,legacyImages,name->{
            Uri uri=resolve(name);
            if(uri==null)throw new IllegalArgumentException("legacy archive missing: "+name);
            try(ParcelFileDescriptor fd=openDescriptor(uri)){
                if(fd==null)throw new IllegalStateException("cannot inspect legacy archive");
                long bytes=fd.getStatSize();
                if(bytes<0)bytes=Os.lseek(fd.getFileDescriptor(),0,OsConstants.SEEK_END);
                return bytes;
            }
        });
        java.util.LinkedHashMap<String,String> duplicates=ArchiveLayerPolicy.duplicates(base,localArchives,
            new ArchiveLayerPolicy.Resources(){
                @Override public long size(String path) throws Exception {
                    Uri uri=resolve(path);
                    if(uri==null)return -1;
                    try(ParcelFileDescriptor fd=openDescriptor(uri)){
                        if(fd==null)throw new IllegalStateException("cannot open archive");
                        long length=fd.getStatSize();
                        return length>=0?length:Os.lseek(fd.getFileDescriptor(),0,OsConstants.SEEK_END);
                    }
                }
                @Override public InputStream open(String path) throws Exception {
                    Uri uri=resolve(path);
                    return uri==null?null:openInput(uri);
                }
            });
        duplicateArchives.clear();
        for(java.util.Map.Entry<String,String> entry:duplicates.entrySet())
            duplicateArchives.put(key(entry.getKey()),entry.getValue());
        for(String name:base){
            if(duplicates.containsKey(name)){
                DiagnosticLog.write("archive","base copy skipped: "+name+" = "+duplicates.get(name));
            }else paths.add(name);
        }
        for (String name : paths) {
            if (!name.endsWith(".arc") || name.equals("savedata.arc")) continue;
            Uri uri = resolve(name);
            if(uri==null)throw new IllegalArgumentException("declared patch archive missing: "+name);
            ParcelFileDescriptor fd = openDescriptor(uri);
            if (fd == null) throw new IllegalStateException("cannot open archive");
            long length = fd.getStatSize();
            if (length < 0) length = Os.lseek(fd.getFileDescriptor(), 0, OsConstants.SEEK_END);
            rows.add(name + "\t" + fd.detachFd() + "\t" + length+"\t"+
                patch.archiveScope(name,"local".equals(translationMode())));
        }
        return rows.toArray(new String[rows.size()]);
    }
    public static String openArchive(String name) throws Exception{
        if("blocked".equals(archiveScope(name)))throw new IllegalArgumentException("archive is outside active text mode");
        if(duplicateArchives.containsKey(key(name))){
            DiagnosticLog.write("archive","duplicate local patch registration skipped: "+name);
            return "ABSENT";
        }
        Uri uri=resolve(name);
        if(uri==null){
            String stem=name.toLowerCase(Locale.ROOT).endsWith(".arc")?name.substring(0,name.length()-4):name;
            if(resolve(stem)!=null)throw new IllegalStateException("dynamic directory archive provider unavailable: "+stem);
            DiagnosticLog.write("archive","optional resource absent: "+name);
            return "ABSENT";
        }
        ParcelFileDescriptor fd=openDescriptor(uri);
        if(fd==null)throw new IllegalStateException("cannot open dynamic archive");
        try{
            long length=fd.getStatSize();
            if(length<0)length=Os.lseek(fd.getFileDescriptor(),0,OsConstants.SEEK_END);
            return fd.detachFd()+"\t"+length;
        }finally{fd.close();}
    }
    public static String[] resourceNames() throws Exception{
        ArrayList<String> names=new ArrayList<String>();
        for(String name:children(rootId).keySet()){
            int dot=name.lastIndexOf('.');
            String ext=dot<0?"":name.substring(dot+1);
            if(java.util.Arrays.asList("mjo","cfg","env","png","bmp","rct","rc8","wav","ogg","wma","dat","txt").contains(ext))
                names.add(name);
        }
        for(PatchManifest.Layer layer:patches().layers){
                String path=layer.directory;
                Uri overlay=resolve(path);
                if(overlay!=null)for(String name:children(documentId(overlay)).keySet()){
                    if(name.matches(".*\\.(mjo|cfg|env|txt)"))if(!names.contains(name))names.add(name);
                }
        }
        return names.toArray(new String[names.size()]);
    }

    private static long[] engineMetadata(Uri uri) {
        try {
            if (fileMode) {
                File file = new File(uri.getPath());
                return file.isFile() ? new long[] {file.length(), file.lastModified()} : null;
            }
            try (Cursor cursor = context.getContentResolver().query(uri, new String[] {
                    DocumentsContract.Document.COLUMN_SIZE,
                    "date_modified"}, null, null, null)) {
                if (cursor == null || !cursor.moveToFirst() || cursor.isNull(0) || cursor.isNull(1)) return null;
                long size = cursor.getLong(0), modified = cursor.getLong(1);
                return size >= 0 && modified >= 0 ? new long[] {size, modified} : null;
            }
        } catch (Exception unavailable) {
            return null;
        }
    }

    public static String[] engineFeatures() throws Exception {
        ArrayList<String> paths = new ArrayList<String>();
        for (String name : children(rootId).keySet()) {
            if (name.endsWith(".exe")) paths.add(name);
        }
        String bin = children(rootId).get("bin");
        if (bin != null) {
            for (String name : children(bin).keySet()) {
                if (name.endsWith(".exe")) paths.add("bin/" + name);
            }
        }
        java.util.Collections.sort(paths);
        ArrayList<String> rows = new ArrayList<String>();
        for (String path : paths) {
            final EngineFeatures.EngineInput implementation;
            Uri uri = resolve(path);
            long[] metadata = engineMetadata(uri);
            try (InputStream input = openInput(uri)) {
                if (input == null) throw new IllegalStateException("cannot fingerprint game engine");
                implementation = metadata == null ? EngineFeatures.readStream(input) :
                    EngineFeatures.readStream(input, sourceIdentity + "\n" + path, metadata[0], metadata[1]);
            }catch(Exception unavailable){
                DiagnosticLog.write("engine","optional engine version hints unavailable: "+path);
                continue;
            }
            String[] features=implementation.features();
            if(features.length==0)continue;
            rows.add("engine-source:begin");
            for(String feature:features)rows.add(feature);
            rows.add("engine-source:end");
        }
        return rows.toArray(new String[rows.size()]);
    }

    public static byte[] readFile(String name) throws Exception {
        if (name.startsWith("save://")) {
            File file = saved(name.substring(7));
            if (!file.isFile()) return null;
            if(file.getName().endsWith(".mjb"))return SaveChunkIO.read(file);
            try (InputStream input = new FileInputStream(file)) { return readBounded(input); }
        }
        PatchManifest manifest=patches();
        if(name.startsWith("patches/images/")){
            if(manifest.imageDirectory.isEmpty())return null;
            name=manifest.imageDirectory+name.substring("patches/images".length());
        }else if(name.startsWith("patches/fonts/"))
            name=manifest.fontDirectory+name.substring("patches/fonts".length());
        Uri uri = resolve(name);
        if (uri == null) return null;
        try (InputStream input = openInput(uri)) {
            if (input == null) return null;
            return readBounded(input);
        }
    }

    public static byte[] asset(String path) throws Exception {
        try (InputStream input = context.getAssets().open(path)) { return readBounded(input); }
    }
    public static String service(String action,String value) throws Exception{
        if(action.equals("audio_source_mode")){
            if(!value.equals("get")){
                if(!value.equals("direct")&&!value.equals("materialize"))
                    throw new IllegalArgumentException("audio source mode");
                boolean direct=value.equals("direct");
                if(audioDirectSources!=direct)MediaSourceRegistry.clear();
                audioDirectSources=direct;
                if(!context.getSharedPreferences("media",0).edit()
                    .putBoolean("direct_audio",audioDirectSources).commit())
                    throw new java.io.IOException("cannot persist audio source mode");
            }
            return audioDirectSources?"direct":"materialize";
        }
        if(action.equals("checker_begin"))return ExternalChecker.begin((Activity)context,value,tree);
        if(action.equals("checker_poll"))return ExternalChecker.poll(value);
        if(action.equals("checker_cancel"))return ExternalChecker.cancel(value);
        if(action.equals("font_quality")){
            fontQualityMode=Integer.parseInt(value);return "OK";
        }
        if(action.equals("system_lcid")){
            Locale locale=Locale.getDefault();String language=locale.getLanguage(),country=locale.getCountry();
            int result=0x1000;
            if(language.equals("ja"))result=0x411;
            else if(language.equals("zh"))result=country.equals("TW")?0x404:country.equals("HK")?0xc04:country.equals("SG")?0x1004:0x804;
            else if(language.equals("en"))result=country.equals("GB")?0x809:country.equals("AU")?0xc09:country.equals("CA")?0x1009:0x409;
            else if(language.equals("ko"))result=0x412;
            else if(language.equals("de"))result=0x407;
            else if(language.equals("fr"))result=0x40c;
            else if(language.equals("es"))result=0xc0a;
            else if(language.equals("ru"))result=0x419;
            else if(language.equals("it"))result=0x410;
            else if(language.equals("pt"))result=country.equals("BR")?0x416:0x816;
            return Integer.toString(result);
        }
        if(action.equals("force_key_paste")){
            final Activity owner=(Activity)context;
            final String[] response={null};
            final CountDownLatch completed=new CountDownLatch(1);
            Runnable paste=new Runnable(){@Override public void run(){
                try{
                    android.view.View focused=owner.getCurrentFocus();
                    if(!owner.hasWindowFocus()||!(focused instanceof android.widget.TextView)
                        ||!((android.widget.TextView)focused).onTextContextMenuItem(android.R.id.paste))
                        response[0]="error no focused editable text target accepted paste";
                    else response[0]="OK";
                }catch(RuntimeException error){response[0]="error paste failed: "+error;}
                finally{completed.countDown();}
            }};
            if(android.os.Looper.myLooper()==android.os.Looper.getMainLooper())paste.run();
            else owner.runOnUiThread(paste);
            completed.await();
            if(!"OK".equals(response[0]))throw new IllegalStateException(response[0]);
            return "OK";
        }
        if(action.equals("open_url")||action.equals("open_help")){
            Uri uri=action.equals("open_url")?Uri.parse(value):resolve(value);
            if(uri==null)throw new IllegalArgumentException("help document unavailable");
            android.content.Intent intent=new android.content.Intent(android.content.Intent.ACTION_VIEW,uri);
            intent.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
            if(intent.resolveActivity(context.getPackageManager())==null)
                throw new IllegalStateException("no application can open requested document");
            context.startActivity(intent);return "OK";
        }
        if(action.equals("clipboard_set")){
            clipboard.setPrimaryClip(android.content.ClipData.newPlainText("",value));return "OK";
        }
        if(action.equals("clipboard_get")){
            android.content.ClipData data=clipboard.getPrimaryClip();
            if(data==null||data.getItemCount()==0)return "";
            CharSequence text=data.getItemAt(0).coerceToText(context);
            return text==null?"":text.toString();
        }
        if(action.equals("clipboard_changed")){
            boolean changed=clipboardChanged;clipboardChanged=false;return changed?"1":"0";
        }
        throw new IllegalArgumentException("unsupported host service: "+action);
    }
    private static File scriptFile(String name) throws Exception {
        name=name.replace('\\','/');
        if(name.length()==0||name.length()>1024||name.startsWith("/")||name.indexOf(':')>=0||name.indexOf('\0')>=0)
            throw new IllegalArgumentException("invalid script output path");
        for(String part:name.split("/"))if(part.equals(".."))
            throw new IllegalArgumentException("parent script output path");
        if(textIdentity==null)throw new IllegalStateException("script output identity is not initialized");
        File base=new File(gameFiles,"script-files/text-v2/"+textIdentity);
        File file=new File(base,name);
        if(!file.getCanonicalPath().startsWith(base.getCanonicalPath()+File.separator))
            throw new IllegalArgumentException("script output escaped game directory");
        return file;
    }
    public static byte[] readScriptFile(String name) throws Exception {
        File file=scriptFile(name);
        if(!file.isFile())return null;
        try(InputStream input=new FileInputStream(file)){return readBounded(input);}
    }
    public static void writeScriptFile(String name,byte[] data) throws Exception {
        if(data.length>64*1024*1024)throw new IllegalArgumentException("script output size limit");
        File file=scriptFile(name),parent=file.getParentFile();
        if(!parent.isDirectory()&&!parent.mkdirs())throw new IllegalStateException("script output directory");
        File pending=new File(parent,file.getName()+".writing");
        try {
            try(FileOutputStream output=new FileOutputStream(pending)){
                output.write(data);output.getFD().sync();
            }
            Os.rename(pending.getAbsolutePath(),file.getAbsolutePath());
        }finally{if(pending.exists())pending.delete();}
    }

    private static byte[] readBounded(InputStream input) throws Exception {
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        byte[] buffer = new byte[65536];
        int count;
        while ((count = input.read(buffer)) != -1) {
            if (output.size() + count > 64 * 1024 * 1024)
                throw new IllegalStateException("resource exceeds memory read limit");
            output.write(buffer, 0, count);
        }
        return output.toByteArray();
    }

    public static byte[] convert(byte[] text, String from, String to) throws Exception {
        if(pcFont!=null)return pcFont.codec.convert(text,from,to);
        return TextCodec.convert(text, from, to);
    }

    private static ActivityManager.MemoryInfo renderMemory(){
        ActivityManager.MemoryInfo memory=new ActivityManager.MemoryInfo();
        ActivityManager manager=(ActivityManager)context.getSystemService(Context.ACTIVITY_SERVICE);
        if(manager!=null)manager.getMemoryInfo(memory);
        return memory;
    }

    private static void configureGlyphCache(){
        ActivityManager manager=(ActivityManager)context.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo memory=renderMemory();
        int heap=manager==null?0:manager.getMemoryClass();
        boolean low=manager==null||manager.isLowRamDevice()||memory.lowMemory
            ||memory.availMem<512*RenderMemoryPolicy.MIB;
        glyphCache=new GlyphCache(RenderMemoryPolicy.glyphEntries(memory.totalMem,heap,low),
            RenderMemoryPolicy.glyphBytes(memory.totalMem,heap,low));
    }

    /** Called once game dimensions are known; budgets native decoded-image RAM. */
    public static long imageCacheBudgetBytes(int width,int height){
        ActivityManager manager=(ActivityManager)context.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo memory=renderMemory();
        return RenderMemoryPolicy.imageBytes(memory.totalMem,memory.availMem,
            manager==null?0:manager.getMemoryClass(),
            manager==null||manager.isLowRamDevice()||memory.lowMemory,width,height);
    }

    public static int[] bitmap(byte[] encoded) {
        Bitmap bitmap = BitmapFactory.decodeByteArray(encoded, 0, encoded.length);
        if (bitmap == null) throw new IllegalStateException("Android bitmap decoder rejected image");
        int w = bitmap.getWidth(), h = bitmap.getHeight();
        if ((long) w * h > 16 * 1024 * 1024) {
            bitmap.recycle(); throw new IllegalStateException("bitmap memory limit");
        }
        int[] result = new int[2 + w * h];
        result[0] = w; result[1] = h;
        bitmap.getPixels(result, 2, w, 0, 0, w, h);
        bitmap.recycle(); return result;
    }

    public static int[] glyphs(String face, int height, int[] steps, String message, boolean boxed) {
        message=displayPcFontText(message);
        final int quality=fontQualityMode==0?1:4;
        int[] codepoints = message.codePoints().toArray();
        if(height<=0||height>4096||steps==null||(boxed?steps.length<2:steps.length!=codepoints.length))
            throw new IllegalArgumentException("invalid glyph host geometry");
        // Measurement and rasterization must use the same font on the first
        // call too; loading a private face after measuring changes wrapping.
        if (customTypeface == null && !patchTypefaceChecked&&"local".equals(translationMode())) {
            try {
                byte[] bytes = readFile("patches/fonts/SourceHanSansSC-Regular.otf");
                if (bytes != null) {
                    File file = MediaCache.materialize(context.getCacheDir(), "private-fonts",
                            "SourceHanSansSC-Regular.otf", bytes);
                    customTypeface = Typeface.createFromFile(file);
                }
                patchTypefaceChecked = true;
            } catch (Exception error) { throw new IllegalStateException("private font load failed", error); }
        }
        int half = boxed ? steps[0] : 0;
        int boxw = boxed ? steps[1] : 0;
        Paint measure = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        Typeface privateFace = privateTypefaces.get(key(PatchTypography.family(face)));
        if(privateFace==null&&!"local".equals(translationMode()))
            privateFace=OriginalTypefaces.resolve(context,PatchTypography.family(face));
        Typeface resolvedFace=PatchTypography.apply(face,privateFace!=null?privateFace:
            customTypeface!=null?customTypeface:Typeface.create(PatchTypography.family(face),Typeface.NORMAL));
        resolvedFace=resolvePcFontFace(resolvedFace);
        StringBuilder cacheKeyBuilder=new StringBuilder(face.length()+message.length()+80);
        cacheKeyBuilder.append(face).append('\0').append(height).append('\0').append(quality)
            .append('\0').append(boxed?1:0);
        for(int step:steps)cacheKeyBuilder.append('\0').append(step);
        cacheKeyBuilder.append('\0').append(message);
        String cacheKey=cacheKeyBuilder.toString();
        int[] cached=glyphCache.get(resolvedFace,cacheKey);
        if(cached!=null)return cached;
        measure.setTypeface(resolvedFace);
        measure.setTextLocale("local".equals(translationMode())?Locale.SIMPLIFIED_CHINESE:Locale.JAPANESE);
        measure.setTextSize(height);
        ArrayList<Integer> advances = new ArrayList<Integer>();
        ArrayList<Integer> xs = new ArrayList<Integer>(), ys = new ArrayList<Integer>();
        int x = 0, y = 0, max = 0;
        for (int i = 0; i < codepoints.length; ++i) {
            int cp = codepoints[i];
            int advance = boxed ? (half == 0
                ? (int)Math.ceil(measure.measureText(new String(Character.toChars(cp))))
                : (cp < 128 ? half : half * 2)) : steps[i];
            if(advance<0)throw new IllegalArgumentException("negative glyph advance");
            if((long)x+advance>Integer.MAX_VALUE)
                throw new IllegalStateException("glyph raster memory limit");
            if (cp == '\n' || (boxed && boxw > 0 && x != 0 && x + advance > boxw)) {
                if((long)y+2L*height>Integer.MAX_VALUE)
                    throw new IllegalStateException("glyph raster memory limit");
                max = Math.max(max, x); x = 0; y += height;
                if (cp == '\n') { advances.add(0); xs.add(-1); ys.add(y); continue; }
            }
            advances.add(advance); xs.add(x); ys.add(y); x += advance;
        }
        int w = Math.max(1, Math.max(max, x)), h = Math.max(height, y + height);
        if ((long) w * h * quality * quality > 16 * 1024 * 1024)
            throw new IllegalStateException("glyph raster memory limit");
        Bitmap bitmap = Bitmap.createBitmap(w * quality, h * quality, Bitmap.Config.ALPHA_8);
        Canvas canvas = new Canvas(bitmap);
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        paint.setTypeface(resolvedFace);
        paint.setTextLocale("local".equals(translationMode())?Locale.SIMPLIFIED_CHINESE:Locale.JAPANESE);
        paint.setTextSize(height * quality);
        paint.setColor(Color.WHITE);
        GlyphCell cell=GlyphCell.measure(paint,codepoints,height*quality,quality);
        for (int i = 0; i < codepoints.length; ++i) {
            if (xs.get(i) < 0) continue;
            String glyph = new String(Character.toChars(codepoints[i]));
            float width = paint.measureText(glyph);
            canvas.save();
            canvas.translate(xs.get(i) * quality, ys.get(i) * quality+cell.baseline);
            canvas.scale(width>0?(advances.get(i)*quality)/width:1,cell.verticalScale);
            canvas.drawText(glyph, 0, 0, paint);
            canvas.restore();
        }
        int samples=quality*quality;
        int scaledHeight=h*quality;
        int rowBytes=bitmap.getRowBytes();
        ByteBuffer scratch=GlyphScratch.acquire(rowBytes*scaledHeight);
        byte[] source=scratch.array();
        bitmap.copyPixelsToBuffer(scratch); bitmap.recycle();
        int[] result = new int[w * h + 2];
        result[0] = w; result[1] = h;
        for (int yy = 0; yy < h; ++yy) for (int xx = 0; xx < w; ++xx) {
            int total = 0;
            for (int sy = 0; sy < quality; ++sy) for (int sx = 0; sx < quality; ++sx)
                total += source[(yy * quality + sy) * rowBytes + xx * quality + sx] & 255;
            result[2 + yy * w + xx] = (total + samples/2) / samples;
        }
        glyphCache.put(resolvedFace,cacheKey,result);
        return result;
    }

    private static File saved(String name) {
        if (!name.matches("[A-Za-z0-9_-][A-Za-z0-9_.-]{0,119}"))
            throw new IllegalArgumentException("invalid save filename");
        return new File(gameFiles, name);
    }

    private static void syncSaveDirectory() throws Exception {
        if (gameFiles == null || !gameFiles.isDirectory())
            throw new IllegalStateException("save directory is unavailable");
        java.io.FileDescriptor descriptor = Os.open(gameFiles.getAbsolutePath(),
            OsConstants.O_RDONLY, 0);
        try { Os.fsync(descriptor); }
        finally { Os.close(descriptor); }
    }

    private static String hex(byte[] bytes) {
        char[] result = new char[bytes.length * 2];
        final String digits = "0123456789abcdef";
        for (int i = 0; i < bytes.length; ++i) {
            result[i * 2] = digits.charAt((bytes[i] & 255) >>> 4);
            result[i * 2 + 1] = digits.charAt(bytes[i] & 15);
        }
        return new String(result);
    }
    public static String hash(byte[] bytes) throws Exception {
        return hex(MessageDigest.getInstance("SHA-256").digest(bytes));
    }
    private static void setMediaError(String value) {
        mediaError=value; mediaErrorSequence.incrementAndGet();
    }
    public static String mediaError() { return mediaError; }
    public static String modalDialog(String action, String token, int flags, String message, String caption) {
        if (action.equals("poll")) return modalDialogs.poll(token);
        if(action.equals("cancel")){
            if(!modalDialogs.cancel(token))return "error dialog token mismatch";
            hideDialog();return "OK";
        }
        if (!action.equals("begin")) throw new IllegalArgumentException("unknown dialog operation");
        modalDialogs.begin(token, flags, message, caption);
        scheduleDialog();
        return "pending";
    }
    private static void scheduleDialog() {
        final Activity activity = (Activity) context;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                final ModalDialogState.Request request = modalDialogs.visible();
                if (request == null || (activeDialogRequest == request && activeDialog != null)) return;
                if (activity.isFinishing() || activity.isDestroyed()) {
                    modalDialogs.fail(request, "Activity unavailable for native dialog"); return;
                }
                try {
                    if((request.flags>>>16)==6){
                        activeDialogRequest=request;activeDialog=PspSavedataDialog.show(activity,request,modalDialogs);return;
                    }
                    if ((request.flags >>> 16) == 5) {
                        activeDialogRequest=request;
                        activeDialog=NativeSlotDialog.show(activity,request,modalDialogs,name->{
                            if(!name.matches("thumb_[A-Za-z0-9_-]{1,100}\\.png"))
                                throw new IllegalArgumentException("invalid native preview filename");
                            return BitmapFactory.decodeFile(saved(name).getAbsolutePath());
                        });
                        return;
                    }
                    if ((request.flags >>> 16) != 0) {
                        final int kind = request.flags >>> 16;
                        final android.widget.LinearLayout form = new android.widget.LinearLayout(activity);
                        form.setOrientation(android.widget.LinearLayout.VERTICAL);
                        int margin = (int)(16 * activity.getResources().getDisplayMetrics().density);
                        form.setPadding(margin, margin, margin, margin);
                        final ArrayList<android.widget.EditText> editors = new ArrayList<android.widget.EditText>();
                        final ArrayList<String> keys = new ArrayList<String>();
                        String[] rows = kind == 1 ? new String[] {request.draft} : request.draft.split("\n");
                        for (String row : rows) {
                            if (kind == 5 && row.indexOf('=') < 0) {
                                android.widget.TextView saved = new android.widget.TextView(activity);
                                saved.setText(row); form.addView(saved); continue;
                            }
                            final android.widget.EditText edit = new android.widget.EditText(activity);
                            if (kind == 1) {
                                edit.setText(row);
                                edit.setFilters(new android.text.InputFilter[] {new android.text.InputFilter.LengthFilter(2047)});
                            } else {
                                int split = row.indexOf('=');
                                if (split < 1) throw new IllegalArgumentException("invalid native settings row");
                                String key = row.substring(0, split); keys.add(key);
                                android.widget.TextView label = new android.widget.TextView(activity);
                                String title = key.equals("musicvolume") ? "Music volume" :
                                    key.equals("soundvolume") ? "Sound volume" :
                                    key.equals("voicevolume") ? "Voice volume" :
                                    key.equals("mojispeed") ? "Text speed" :
                                    key.equals("autospeed") ? "Auto speed" : key.equals("slot") ? "Save slot" : "Effect speed";
                                label.setText(title); form.addView(label);
                                edit.setInputType(android.text.InputType.TYPE_CLASS_NUMBER);
                                edit.setText(row.substring(split + 1));
                            }
                            editors.add(edit); form.addView(edit);
                        }
                        final Runnable saveDraft = new Runnable() {
                            @Override public void run() {
                                StringBuilder data = new StringBuilder();
                                for (int i = 0; i < editors.size(); ++i) {
                                    if (i > 0) data.append('\n');
                                    if (kind != 1) data.append(keys.get(i)).append('=');
                                    data.append(editors.get(i).getText());
                                }
                                request.draft = data.toString();
                            }
                        };
                        for (android.widget.EditText edit : editors)
                            edit.addTextChangedListener(new android.text.TextWatcher() {
                                @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
                                @Override public void onTextChanged(CharSequence s, int start, int before, int count) { saveDraft.run(); }
                                @Override public void afterTextChanged(android.text.Editable text) {}
                            });
                        android.widget.ScrollView scroll = new android.widget.ScrollView(activity);
                        scroll.addView(form);
                        AlertDialog.Builder builder = new AlertDialog.Builder(activity).setCancelable(false)
                            .setTitle(kind == 1 ? request.message : request.caption).setView(scroll)
                            .setPositiveButton(android.R.string.ok, new DialogInterface.OnClickListener() {
                                @Override public void onClick(DialogInterface dialog, int which) {
                                    saveDraft.run(); modalDialogs.completeData(request, request.draft);
                                    if (activeDialogRequest == request) {
                                        activeDialog = null; activeDialogRequest = null;
                                    }
                                }
                            }).setNegativeButton(android.R.string.cancel, new DialogInterface.OnClickListener() {
                                @Override public void onClick(DialogInterface dialog, int which) {
                                    modalDialogs.completeData(request, "");
                                    if (activeDialogRequest == request) {
                                        activeDialog = null; activeDialogRequest = null;
                                    }
                                }
                            });
                        activeDialogRequest = request; activeDialog = builder.create(); activeDialog.show();
                        return;
                    }
                    final int buttons = request.flags & 15;
                    AlertDialog.Builder builder = new AlertDialog.Builder(activity)
                        .setTitle(request.caption).setMessage(request.message).setCancelable(false);
                    int icon = request.flags & 0xf0;
                    if (icon == 16 || icon == 48) builder.setIcon(android.R.drawable.ic_dialog_alert);
                    else if (icon == 32) builder.setIcon(android.R.drawable.ic_dialog_info);
                    final int positive = buttons == 4 ? 6 : buttons == 5 ? 4 : 1;
                    DialogInterface.OnClickListener yes = new DialogInterface.OnClickListener() {
                        @Override public void onClick(DialogInterface dialog, int which) {
                            modalDialogs.complete(request, positive);
                            if (activeDialogRequest == request) {
                                activeDialog = null; activeDialogRequest = null;
                            }
                        }
                    };
                    if (buttons == 4) builder.setPositiveButton(android.R.string.yes, yes);
                    else if (buttons == 5) builder.setPositiveButton("Retry", yes);
                    else builder.setPositiveButton(android.R.string.ok, yes);
                    if (buttons != 0) {
                        builder.setNegativeButton(buttons == 4 ? android.R.string.no : android.R.string.cancel,
                            new DialogInterface.OnClickListener() {
                                @Override public void onClick(DialogInterface dialog, int which) {
                                    modalDialogs.complete(request, buttons == 4 ? 7 : 2);
                                    if (activeDialogRequest == request) {
                                        activeDialog = null; activeDialogRequest = null;
                                    }
                                }
                            });
                    }
                    activeDialogRequest = request;
                    activeDialog = builder.create();
                    activeDialog.show();
                    if(pcFont!=null)pcFont.displayDialog(activeDialog.getWindow().getDecorView());
                    if ((request.flags & 0x300) == 0x100 && buttons != 0)
                        activeDialog.getButton(DialogInterface.BUTTON_NEGATIVE).requestFocus();
                } catch (RuntimeException error) {
                    modalDialogs.fail(request, "native dialog UI failed: " + error);
                }
            }
        });
    }
    private static void hideDialog() {
        final Activity activity = (Activity) context;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (activeDialog != null) activeDialog.dismiss();
                activeDialog = null; activeDialogRequest = null;
            }
        });
    }
    public static void fontFilter(String filter) { fontNameFilter = filter; }
    public static String fontDialog(final String current, final int proportional) throws Exception {
        java.util.TreeSet<String> candidates = new java.util.TreeSet<String>();
        candidates.add(current); candidates.addAll(privateTypefaces.keySet());
        java.util.Collections.addAll(candidates, "sans-serif", "serif", "monospace",
            "sans-serif-condensed", "sans-serif-light");
        final ArrayList<String> choices = new ArrayList<String>();
        Paint probe = new Paint(); probe.setTextSize(24);
        for (String face : candidates) {
            if (face.length() == 0 || face.startsWith("@")) continue;
            Typeface privateFace = privateTypefaces.get(key(face));
            probe.setTypeface(privateFace != null ? privateFace : Typeface.create(face, Typeface.NORMAL));
            if (!probe.hasGlyph("\u3042")) continue;
            boolean fixed = Math.abs(probe.measureText("M") - probe.measureText("i")) < .01f;
            if (!face.contains(fontNameFilter) && proportional == 0 && !fixed) continue;
            choices.add(face);
        }
        if (choices.isEmpty()) throw new IllegalStateException("no font matches the native chooser filter");
        final String[] selected = {current};
        final CountDownLatch completed = new CountDownLatch(1);
        ((Activity) context).runOnUiThread(new Runnable() {
            @Override public void run() {
                final String[] names = choices.toArray(new String[choices.size()]);
                new AlertDialog.Builder(context).setTitle("选择字体")
                    .setItems(names, new DialogInterface.OnClickListener() {
                        @Override public void onClick(DialogInterface dialog, int which) {
                            selected[0] = names[which]; completed.countDown();
                        }
                    }).setNegativeButton("取消", new DialogInterface.OnClickListener() {
                        @Override public void onClick(DialogInterface dialog, int which) { completed.countDown(); }
                    }).setOnCancelListener(new DialogInterface.OnCancelListener() {
                        @Override public void onCancel(DialogInterface dialog) { completed.countDown(); }
                    }).show();
            }
        });
        completed.await();
        return selected[0];
    }
    public static void debug(String text) throws Exception {
        try (FileOutputStream output = new FileOutputStream(new File(gameFiles, "last-run.txt"))) {
            output.write(text.getBytes(StandardCharsets.UTF_8));
        }
        android.util.Log.i("MajiroPlayer", text);
    }
    public static void diagnosticOutput(String text, String script, int offset) throws Exception {
        String line = script + "@" + Integer.toHexString(offset) + ": " + text + "\n";
        File log=new File(gameFiles,"debugout.log");
        byte[] bytes=line.getBytes(StandardCharsets.UTF_8);
        if (log.length()+Math.min(bytes.length,1024*1024)>1024*1024) {
            File previous=new File(gameFiles,"debugout.previous.log");
            if(log.length()>1024*1024) {
                byte[] tail=new byte[1024*1024];
                try(java.io.RandomAccessFile input=new java.io.RandomAccessFile(log,"r")) {
                    input.seek(input.length()-tail.length);input.readFully(tail);
                }
                SaveChunkIO.replace(previous,tail);java.nio.file.Files.delete(log.toPath());
            } else java.nio.file.Files.move(log.toPath(),previous.toPath(),
                java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        }
        try (FileOutputStream output = new FileOutputStream(log, true)) {
            output.write(bytes,0,Math.min(bytes.length,1024*1024));
        }
        android.util.Log.i("MajiroScript", line);
    }
    public static synchronized boolean loadFont(String name) throws Exception {
        String fontKey = key(name);
        if (loadedPrivateFonts.contains(fontKey)) return true;
        byte[] bytes = readFile(name);
        if (bytes == null) bytes = readFile("font/" + name);
        if (bytes == null) return false;
        File file = MediaCache.materialize(context.getCacheDir(), "private-fonts", name + ".font", bytes);
        Typeface loaded = Typeface.createFromFile(file);
        privateTypefaces.put(fontKey, loaded);
        glyphCache.clear();
        java.nio.ByteBuffer sfnt = java.nio.ByteBuffer.wrap(bytes).order(java.nio.ByteOrder.BIG_ENDIAN);
        if (bytes.length >= 12 && (sfnt.getInt(0) == 0x00010000 || sfnt.getInt(0) == 0x4f54544f)) {
            int tables = sfnt.getShort(4) & 65535;
            if (12L + tables * 16L > bytes.length) throw new IllegalArgumentException("font table directory");
            for (int i = 0; i < tables; ++i) {
                int at = 12 + i * 16;
                if (sfnt.getInt(at) != 0x6e616d65) continue;
                int start = sfnt.getInt(at + 8), length = sfnt.getInt(at + 12);
                if (start < 0 || length < 6 || (long)start + length > bytes.length)
                    throw new IllegalArgumentException("font name table");
                int count = sfnt.getShort(start + 2) & 65535;
                int strings = sfnt.getShort(start + 4) & 65535;
                if (6L + count * 12L > length) throw new IllegalArgumentException("font name records");
                for (int record = 0; record < count; ++record) {
                    int row = start + 6 + record * 12;
                    int platform = sfnt.getShort(row) & 65535, id = sfnt.getShort(row + 6) & 65535;
                    int size = sfnt.getShort(row + 8) & 65535, offset = sfnt.getShort(row + 10) & 65535;
                    if ((id != 1 && id != 4 && id != 16) || platform != 3) continue;
                    if ((long)strings + offset + size > length) throw new IllegalArgumentException("font name string");
                    String family = new String(bytes, start + strings + offset, size, StandardCharsets.UTF_16BE);
                    privateTypefaces.put(key(family), loaded);
                }
            }
        }
        loadedPrivateFonts.add(fontKey);
        return true;
    }
    public static int wallpaper(int width, int height, int[] argb, int style) throws Exception {
        Bitmap bitmap = Bitmap.createBitmap(argb, width, height, Bitmap.Config.ARGB_8888);
        try {
            android.app.WallpaperManager manager = android.app.WallpaperManager.getInstance(context);
            if (!manager.isWallpaperSupported() || !manager.isSetWallpaperAllowed()) return 0;
            int desiredWidth = Math.max(width, manager.getDesiredMinimumWidth());
            int desiredHeight = Math.max(height, manager.getDesiredMinimumHeight());
            Bitmap output = bitmap;
            if (style == 1) {
                output = Bitmap.createBitmap(desiredWidth, desiredHeight, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(output);
                for (int y = 0; y < desiredHeight; y += height)
                    for (int x = 0; x < desiredWidth; x += width) canvas.drawBitmap(bitmap, x, y, null);
            } else if (style == 2) output = Bitmap.createScaledBitmap(bitmap, desiredWidth, desiredHeight, true);
            else {
                output = Bitmap.createBitmap(desiredWidth, desiredHeight, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(output); canvas.drawColor(Color.BLACK);
                canvas.drawBitmap(bitmap, (desiredWidth-width)/2f, (desiredHeight-height)/2f, null);
            }
            try { manager.setBitmap(output, null, true, android.app.WallpaperManager.FLAG_SYSTEM); }
            finally { if (output != bitmap) output.recycle(); }
            return 1;
        } finally { bitmap.recycle(); }
    }

    public static String storage(String request) throws Exception {
        if(request.equals("psp_savedata_catalog"))return "OK data\n"+pspSavedata.catalog();
        if(request.startsWith("psp_savedata_read ")){
            String[] fields=request.split(" ",-1);
            if(fields.length!=3)throw new IllegalArgumentException("savedata read signature");
            return "OK data\n"+pspSavedata.read(fields[1],fields[2]);
        }
        if(request.startsWith("psp_savedata_delete\n"))return "OK data\n"+pspSavedata.delete(request.substring(20));
        if(request.startsWith("psp_allocation_probe\n"))return PspStorageCapacity.request(gameFiles,request);
        if (request.equals("save_capacity")) {
            if (gameFiles == null || !gameFiles.isDirectory())
                throw new IllegalStateException("save directory is unavailable");
            return "OK " + gameFiles.getUsableSpace();
        }
        int newline = request.indexOf('\n');
        String head = newline < 0 ? request : request.substring(0, newline);
        String body = newline < 0 ? "" : request.substring(newline + 1);
        if(head.equals("save_gc_begin"))return saveObjectCatalog.begin();
        if(head.equals("save_gc_close")){saveObjectCatalog.close();return "OK";}
        if(head.startsWith("save_gc_indexes "))return saveObjectCatalog.indexes(head.substring(16));
        if(head.startsWith("save_gc_check "))return saveObjectCatalog.check(head.substring(14));
        if(head.startsWith("save_gc_next "))return saveObjectCatalog.next(head.substring(13));
        if(head.startsWith("save_gc_delete "))return saveObjectCatalog.delete(head.substring(15),body);
        if(head.startsWith("save_gc_pack "))return saveObjectCatalog.pack(head.substring(13),body);
        if (head.equals("sha256"))
            return "OK " + hex(MessageDigest.getInstance("SHA-256").digest(body.getBytes(StandardCharsets.UTF_8)));
        if(head.equals("save_legacy_identity")){
            if(legacySaveIdentity==null)throw new IllegalStateException("legacy save identity is not initialized");
            return "OK "+legacySaveIdentity;
        }
        if(head.equals("save_legacy_catalog"))return "OK data\n"+saveMigration.catalog();
        if(head.startsWith("save_legacy_read ")||head.startsWith("save_legacy_copy ")){
            String[] parts=head.split(" ",-1);
            if(parts.length!=3)throw new IllegalArgumentException("legacy save request");
            int root=Integer.parseInt(parts[1]);
            if(parts[0].equals("save_legacy_copy")){saveMigration.copy(root,parts[2]);return "OK";}
            byte[] data=saveMigration.read(root,parts[2]);
            return data==null?"OK absent":"OK data\n"+new String(data,StandardCharsets.UTF_8);
        }
        int split = head.indexOf(' ');
        String action = split < 0 ? head : head.substring(0, split);
        String name = split < 0 ? "" : head.substring(split + 1);
        File file = saved(name);
        if (action.equals("save_exists")) return file.isFile() ? "OK 1" : "OK 0";
        if (action.equals("save_read")) {
            if (!file.isFile()) return "OK absent";
            if (name.endsWith(".mjb")) return "OK data\n"+new String(SaveChunkIO.read(file),StandardCharsets.UTF_8);
            try (InputStream input = new FileInputStream(file)) {
                return "OK data\n" + new String(readBounded(input), StandardCharsets.UTF_8);
            }
        }
        if (action.equals("save_delete")) {
            if (file.exists() && !file.delete()) throw new IllegalStateException("save deletion failed");
            syncSaveDirectory();
            saveObjectCatalog.changed(name);
            return "OK";
        }
        if (action.equals("save_write")) {
            if(name.endsWith(".mjb")) {
                SaveChunkIO.replace(file,SaveChunkIO.encode(body.getBytes(StandardCharsets.UTF_8)));
                syncSaveDirectory();return "OK";
            }
            SaveChunkIO.replace(file,body.getBytes(StandardCharsets.UTF_8));
            syncSaveDirectory();
            saveObjectCatalog.changed(name);
            return "OK";
        }
        throw new IllegalArgumentException("unknown storage operation: " + action);
    }

    public static void savePng(String name, int width, int height, int[] argb) throws Exception {
        if (!name.startsWith("save://")) throw new IllegalArgumentException("PNG outside save directory");
        Bitmap bitmap = Bitmap.createBitmap(argb, width, height, Bitmap.Config.ARGB_8888);
        File destination = saved(name.substring(7)), pending = saved(name.substring(7) + ".writing");
        try {
            try (FileOutputStream output = new FileOutputStream(pending)) {
                if (!bitmap.compress(Bitmap.CompressFormat.PNG, 0, output))
                    throw new IllegalStateException("PNG encode failed");
                output.getFD().sync();
            }
            Os.rename(pending.getAbsolutePath(), destination.getAbsolutePath());
            syncSaveDirectory();
        } finally { bitmap.recycle();java.nio.file.Files.deleteIfExists(pending.toPath()); }
    }

    public static String cacheMediaFile(String name) throws Exception {
        Uri uri = resolve(name);
        if (uri == null) return null;
        if (audioDirectSources) {
            if (fileMode) {
                File file = new File(uri.getPath()).getAbsoluteFile();
                return MediaSourceRegistry.loose(context, context.getCacheDir(), uri,
                    file.getAbsolutePath(), null, file.length());
            }
            ParcelFileDescriptor descriptor = null;
            try {
                descriptor = openDescriptor(uri);
                if (descriptor == null) throw new java.io.IOException("cannot open loose audio: " + name);
                long size = descriptor.getStatSize();
                if (size < 0) size = Os.lseek(descriptor.getFileDescriptor(), 0, OsConstants.SEEK_END);
                if (size < 0) throw new java.io.IOException("loose audio is not seekable: " + name);
                return MediaSourceRegistry.loose(context, context.getCacheDir(), uri, null, descriptor, size);
            } catch (java.io.FileNotFoundException missingLooseFile) {
                if (descriptor != null) descriptor.close();
                return null;
            } catch (Exception directFailure) {
                if (descriptor != null) descriptor.close();
                DiagnosticLog.write("media","direct loose source unavailable; materializing "+name+": "+directFailure);
            }
        }
        try (InputStream input = openInput(uri)) {
            if (input == null) throw new java.io.IOException("cannot open loose audio: " + name);
            File file = MediaCache.materialize(context.getCacheDir(), "media", name, input, -1);
            return file.getAbsolutePath();
        } catch (java.io.FileNotFoundException missingLooseFile) {
            return null;
        }
    }

    public static String cacheMediaRegion(String name, int descriptor, long offset, long length) throws Exception {
        ParcelFileDescriptor source = ParcelFileDescriptor.fromFd(descriptor);
        boolean registered = false;
        try {
            long size = source.getStatSize();
            if (size >= 0 && (offset < 0 || offset > size || length < 0 || length > size - offset))
                throw new java.io.IOException("audio member is outside its archive");
            if (audioDirectSources && size >= 0) try {
                String path = MediaSourceRegistry.region(context.getCacheDir(), name, source, offset, length, size);
                registered = true;
                return path;
            } catch (Exception directFailure) {
                DiagnosticLog.write("media","direct archive source unavailable; materializing "+name+": "+directFailure);
            }
            InputStream input = new MediaSliceInputStream(offset, length, (position, buffer, at, count) -> {
                for (;;) {
                    try { return Os.pread(source.getFileDescriptor(), buffer, at, count, position); }
                    catch (android.system.ErrnoException error) {
                        if (error.errno != OsConstants.EINTR) throw new java.io.IOException(error);
                    }
                }
            });
            File file = MediaCache.materialize(context.getCacheDir(), "media", name, input, length);
            return file.getAbsolutePath();
        } finally {
            if (!registered) source.close();
        }
    }

    public static boolean isMediaCacheValid(String path, long expectedSize) throws Exception {
        if (MediaSourceRegistry.valid(path, expectedSize)) return true;
        if (MediaSourceRegistry.managedPath(path)) return false;
        return MediaCache.isValid(new File(path), expectedSize);
    }

    public static long duration(String path) throws Exception {
        MediaMetadataRetriever metadata = new MediaMetadataRetriever();
        MediaSourceRegistry.Lease source = MediaSourceRegistry.acquire(path);
        try {
            source.set(metadata, context);
            return Long.parseLong(metadata.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION));
        } finally {
            source.close();
            metadata.release();
        }
    }
    public static String[] movies() throws Exception {
        String directory = children(rootId).get("movie");
        if (directory == null) return new String[0];
        ArrayList<String> rows = new ArrayList<String>();
        for (String name : children(directory).keySet()) {
            rows.add(name + "\t" + movieDuration(name));
        }
        return rows.toArray(new String[rows.size()]);
    }
    public static long movieDuration(String name) throws Exception {
        if(name.indexOf('/')>=0||name.indexOf('\\')>=0||name.equals(".."))
            throw new IllegalArgumentException("movie basename");
        Long cached=movieDurations.get(name);
        if(cached!=null)return cached;
        Uri uri=resolve("movie/"+name);
        if(uri==null)return -1;
        long duration=name.endsWith(".wmv")?asfDuration(uri):IjkVideo.duration(context,uri);
        movieDurations.put(name,duration);
        return duration;
    }
    private static byte[] exact(InputStream input, int length) throws Exception {
        byte[] result = new byte[length];
        int offset = 0;
        while (offset < length) {
            int count = input.read(result, offset, length - offset);
            if (count < 0) throw new IllegalStateException("truncated ASF metadata");
            offset += count;
        }
        return result;
    }
    private static long little64(byte[] data, int offset) {
        long result = 0;
        for (int i = 7; i >= 0; --i) result = (result << 8) | (data[offset + i] & 255);
        return result;
    }
    private static void skipExact(InputStream input, long length) throws Exception {
        while (length > 0) {
            long skipped = input.skip(length);
            if (skipped == 0) {
                if (input.read() == -1) throw new IllegalStateException("truncated ASF object");
                skipped = 1;
            }
            length -= skipped;
        }
    }
    private static long asfDuration(Uri uri) throws Exception {
        try (InputStream input = openInput(uri)) {
            byte[] header = exact(input, 30);
            byte[] signature = {(byte)0x30,0x26,(byte)0xb2,0x75,(byte)0x8e,0x66,(byte)0xcf,0x11,
                (byte)0xa6,(byte)0xd9,0, (byte)0xaa,0,0x62,(byte)0xce,0x6c};
            for (int i = 0; i < 16; ++i)
                if (header[i] != signature[i]) throw new IllegalStateException("invalid ASF signature");
            long size = little64(header, 16);
            long count = ((long)(header[24]&255)) | ((long)(header[25]&255)<<8)
                | ((long)(header[26]&255)<<16) | ((long)(header[27]&255)<<24);
            if (size > 16 * 1024 * 1024 || count > 10000) throw new IllegalStateException("ASF header limit");
            long offset = 30;
            for (long i = 0; i < count; ++i) {
                byte[] object = exact(input, 24);
                long length = little64(object, 16);
                if (length < 24 || length > size - offset) throw new IllegalStateException("ASF object bounds");
                boolean properties = object[0] == (byte)0xa1 && object[1] == (byte)0xdc
                    && object[2] == (byte)0xab && object[3] == (byte)0x8c;
                if (properties) {
                    byte[] body = exact(input, (int)Math.min(length - 24, 80));
                    if (body.length < 64) throw new IllegalStateException("ASF file properties missing");
                    long duration = little64(body, 40) / 10000 - little64(body, 56);
                    if (duration <= 0) throw new IllegalStateException("ASF duration invalid");
                    return duration;
                }
                skipExact(input, length - 24); offset += length;
            }
            throw new IllegalStateException("ASF duration not found");
        }
    }

    public static int movie(final String action, final String path, final int volume,
                                         final boolean loop, final long from, final long to) throws Exception {
        if(action.equals("status"))return MovieTextures.status();
        if(action.equals("width"))return MovieTextures.width();
        if(action.equals("height"))return MovieTextures.height();
        if(action.equals("volume") || action.equals("texture_volume")){
            movieVolume=volume;MovieTextures.volume(volume);return 0;
        }
        if(action.equals("stop") || action.equals("texture_stop")){
            MovieTextures.stop();return 0;
        }
        if(!action.equals("play") && !action.equals("play_repeat") &&
           !action.equals("play_fromto") && !action.equals("texture_play"))
            throw new IllegalArgumentException("unknown movie operation: "+action);
        Uri uri=resolve(path);
        if(uri==null)throw new IllegalStateException("movie resource unavailable: "+path);
        movieVolume=volume;
        return MovieTextures.play(context,uri,loop,from,to,volume);
    }
    public static synchronized int[] movieFrame() throws Exception {
        return MovieTextures.frame();
    }
    public static synchronized int[] movieCpuFrame() throws Exception {
        return MovieTextures.cpuFrame();
    }
    public static int[] movieSharedFrame(){return MovieTextures.sharedFrame();}
    public static long moviePosition() throws Exception {return MovieTextures.position();}
    public static int restoreMovie(String action,String path,int volume,boolean loop,
                                   long from,long to,long position) throws Exception {
        Uri uri=resolve(path);
        if(uri==null)throw new IllegalStateException("movie resource unavailable: "+path);
        movieVolume=volume;
        return MovieTextures.play(context,uri,loop,from,to,volume,position);
    }
    public static String externalSave(String action,String data) throws Exception {
        return ExternalSaveIO.exchange((Activity)context,action,data);
    }
    private static final class AudioRequest {
        final String channel;
        final int offset;
        MediaPlayer player, next;
        MediaSourceRegistry.Lease source, nextSource;
        android.media.PlaybackParams playbackParams;
        int gain, pan;
        boolean mainPrepared, nextPrepared, linked, seekIssued, seekComplete, finished;
        AudioRequest(String channel, int offset, int gain, int pan) {
            this.channel = channel;
            this.offset = offset;
            this.gain = gain;
            this.pan = pan;
            this.seekComplete = offset <= 0;
        }
    }

    public static synchronized boolean audioFrequency(String id,int hertz) throws Exception {
        MediaPlayer player=currentAudio(id);
        if(player==null)return false;
        if(hertz<=0)throw new IllegalArgumentException("audio playback frequency must be positive");
        String path=audioSourcePaths.get(id);
        if(path==null)throw new IllegalStateException("audio source rate unavailable");
        AudioRequest request=audioRequests.get(id);
        MediaSourceRegistry.Lease source=request!=null?request.source:MediaSourceRegistry.acquire(path);
        int original=0;
        android.media.MediaExtractor extractor=new android.media.MediaExtractor();
        try{
            source.set(extractor,context);
            for(int i=0;i<extractor.getTrackCount();++i){
                android.media.MediaFormat format=extractor.getTrackFormat(i);
                String mime=format.getString(android.media.MediaFormat.KEY_MIME);
                if(mime!=null&&mime.startsWith("audio/")&&format.containsKey(android.media.MediaFormat.KEY_SAMPLE_RATE)){
                    original=format.getInteger(android.media.MediaFormat.KEY_SAMPLE_RATE);break;
                }
            }
        }finally{
            extractor.release();
            if(request==null)source.close();
        }
        if(original<=0)throw new IllegalStateException("audio sample rate missing");
        float ratio=(float)hertz/original;
        if(ratio<0.25f||ratio>4f)throw new IllegalArgumentException("audio frequency ratio outside Android range");
        android.media.PlaybackParams params=new android.media.PlaybackParams().setSpeed(ratio).setPitch(ratio);
        if(request!=null){
            request.playbackParams=params;
            if(request.mainPrepared)applyPlaybackParams(request.player,params);
            if(request.next!=null&&request.nextPrepared)applyPlaybackParams(request.next,params);
        }else applyPlaybackParams(player,params);
        return true;
    }
    private static void applyPlaybackParams(MediaPlayer player,android.media.PlaybackParams params) {
        boolean wasPlaying=player.isPlaying();
        player.setPlaybackParams(params);
        if(!wasPlaying&&player.isPlaying())player.pause();
    }
    private static final HashMap<String,String> audioSourcePaths=new HashMap<String,String>();

    private static synchronized void closeVideo() {
        MovieTextures.stop();
        movieState = 0;
        if (video != null) { video.release(); video = null; }
        if (videoSurface != null) {
            ViewGroup parent = (ViewGroup) videoSurface.getParent();
            if (parent != null) parent.removeView(videoSurface);
            videoSurface = null;
        }
    }

    private static void retireAudio(String channel) {
        AudioRequest request=audioRequests.remove(channel);
        MediaPlayer current=players.remove(channel),next=nextPlayers.remove(channel);
        if(current!=null){
            audioLifecycle.removed(current);
            try{current.release();}catch(RuntimeException error){setMediaError("audio release failed: "+error);}
        }
        if(next!=null&&next!=current)try{next.release();}catch(RuntimeException error){setMediaError("audio loop release failed: "+error);}
        if(request!=null){
            if(request.source!=null)request.source.close();
            if(request.nextSource!=null)request.nextSource.close();
        }
    }

    private static void failAudio(AudioRequest request,String message) {
        if(audioRequests.get(request.channel)!=request)return;
        setMediaError(message);
        retireAudio(request.channel);
        audioCompletion.put(request.channel,true);
    }

    private static void finishAudioPreparation(AudioRequest request) throws Exception {
        if(audioRequests.get(request.channel)!=request||request.finished||
           !request.mainPrepared||!request.nextPrepared)return;
        if(request.next!=null&&!request.linked){
            request.player.setNextMediaPlayer(request.next);
            request.linked=true;
        }
        if(request.offset>0&&!request.seekIssued){
            request.seekIssued=true;
            request.player.seekTo(request.offset);
            return;
        }
        if(!request.seekComplete)return;
        request.finished=true;
        request.player.setOnSeekCompleteListener(null);
        audioLifecycle.seekComplete(request.channel,request.player);
    }

    private static void audioPrepared(final AudioRequest request,final MediaPlayer prepared) {
        synchronized(GameBridge.class){
            if(audioRequests.get(request.channel)!=request)return;
            try{
                if(prepared==request.player){
                    request.mainPrepared=true;
                    applyVolume(prepared,request.gain,request.pan);
                    if(request.playbackParams!=null)applyPlaybackParams(prepared,request.playbackParams);
                }else if(prepared==request.next){
                    request.nextPrepared=true;
                    applyVolume(prepared,request.gain,request.pan);
                    if(request.playbackParams!=null)applyPlaybackParams(prepared,request.playbackParams);
                }else return;
                finishAudioPreparation(request);
            }catch(Exception failure){failAudio(request,"audio preparation failed: "+failure);}
        }
    }

    public static synchronized boolean audio(String action, String id, String file, String loopFile,
                                               boolean loop, int volume, int pan, int fade, int offset,
                                               boolean initiallyPaused) throws Exception {
        MediaPlayer player = currentAudio(id);
        if (action.equals("playing")) return audioLifecycle.active(id);
        if(action.equals("completed"))return audioCompletion.containsKey(id)&&audioCompletion.get(id);
        if(action.equals("stat_reset")){audioCompletion.put(id,false);return true;}
        if(action.equals("replace")){
            if(player==null||!audioLifecycle.active(id))return true;
            action="play";
        }
        if (action.equals("pause")) return audioLifecycle.pause(id);
        if (action.equals("resume")) return audioLifecycle.resume(id);
        if (action.equals("stop")) {
            audioFades.remove(id);
            retireAudio(id);
            audioSourcePaths.remove(id);levels.remove(id);
            return true;
        }
        if (action.equals("play")) {
            audioFades.remove(id);
            retireAudio(id);
            final AudioRequest request=new AudioRequest(id,offset,volume,pan);
            request.source=MediaSourceRegistry.acquire(file);
            if(loopFile.length()!=0)request.nextSource=MediaSourceRegistry.acquire(loopFile);
            audioRequests.put(id,request);
            audioCompletion.put(id,false);
            audioSourcePaths.put(id,file);
            levels.put(id,volume);
            try {
                request.player=new MediaPlayer();
                players.put(id,request.player);
                audioLifecycle.beginSeek(id,initiallyPaused);
                observeAudio(id,request.player);
                request.player.setOnPreparedListener(new MediaPlayer.OnPreparedListener(){
                    @Override public void onPrepared(MediaPlayer prepared){audioPrepared(request,prepared);}
                });
                request.player.setOnSeekCompleteListener(new MediaPlayer.OnSeekCompleteListener(){
                    @Override public void onSeekComplete(MediaPlayer completed){
                        synchronized(GameBridge.class){
                            if(audioRequests.get(id)!=request||completed!=request.player)return;
                            try{request.seekComplete=true;finishAudioPreparation(request);}
                            catch(Exception failure){failAudio(request,"audio seek completion failed: "+failure);}
                        }
                    }
                });
                request.source.set(request.player,context);
                request.player.setLooping(loop&&loopFile.length()==0);
                if(loopFile.length()!=0){
                    request.next=new MediaPlayer();
                    request.nextPrepared=false;
                    nextPlayers.put(id,request.next);
                    observeAudio(id,request.next);
                    request.next.setOnPreparedListener(new MediaPlayer.OnPreparedListener(){
                        @Override public void onPrepared(MediaPlayer prepared){audioPrepared(request,prepared);}
                    });
                    request.nextSource.set(request.next,context);
                    request.next.setLooping(true);
                    final MediaPlayer owner=request.player,next=request.next;
                    request.player.setOnCompletionListener(new MediaPlayer.OnCompletionListener(){
                        @Override public void onCompletion(MediaPlayer completed){
                            synchronized(GameBridge.class){
                                if(players.get(id)==owner&&nextPlayers.get(id)==next)
                                    promoteAudio(id,owner,next);
                            }
                        }
                    });
                }else request.nextPrepared=true;
                request.player.prepareAsync();
                if(request.next!=null)request.next.prepareAsync();
                return true;
            }catch(Exception failure){
                if(audioRequests.get(id)==request){
                    retireAudio(id);
                    audioSourcePaths.remove(id);levels.remove(id);audioCompletion.remove(id);
                }
                throw failure;
            }
        }
        if (player == null) {
            if (action.equals("volume") || action.equals("pan") || action.equals("fadeout")) return true;
            throw new IllegalArgumentException("unknown audio operation: " + action);
        }
        if (action.equals("volume") || action.equals("pan")) {
            if (fade <= 0 || action.equals("pan")) {
                audioFades.remove(id);
                AudioRequest request=audioRequests.get(id);
                if(request!=null){request.gain=volume;request.pan=pan;}
                applyVolume(player, volume, pan);
                MediaPlayer next = nextPlayers.get(id);
                if (next != null) applyVolume(next, volume, pan);
                levels.put(id, volume);
            } else {
                startAudioFade(id,volume,pan,fade,false);
            }
            return true;
        }
        if (action.equals("fadeout")) {
            if(fade<=0)return audio("stop",id,"","",false,0,0,0,0,false);
            startAudioFade(id,0,pan,fade,true);
            return true;
        }
        throw new IllegalArgumentException("unknown audio operation: " + action);
    }

    private static void applyVolume(MediaPlayer player, int volume, int pan) {
        float level = Math.max(0, Math.min(1000, volume)) / 1000f;
        float balance = Math.max(-10000, Math.min(10000, pan)) / 10000f;
        player.setVolume(level * (balance > 0 ? 1 - balance : 1),
                        level * (balance < 0 ? 1 + balance : 1));
    }
    private static final HashMap<String, Integer> levels = new HashMap<String, Integer>();
    private static final HashMap<String, Object> audioFades = new HashMap<String, Object>();

    private static void startAudioFade(final String channel,final int target,final int pan,
                                       final int duration,final boolean stop) {
        final Object ticket=new Object();
        audioFades.put(channel,ticket);
        final int initial=levels.containsKey(channel)?levels.get(channel):1000;
        final long began=android.os.SystemClock.uptimeMillis();
        audioFadeExecutor.schedule(new Runnable(){@Override public void run(){
            long elapsed=android.os.SystemClock.uptimeMillis()-began;
            synchronized(GameBridge.class){
                if(audioFades.get(channel)!=ticket)return;
                try{
                    MediaPlayer owner=currentAudio(channel);
                    if(owner==null){audioFades.remove(channel);return;}
                    if(stop&&elapsed>=duration){
                        audio("stop",channel,"","",false,0,0,0,0,false);return;
                    }
                    int gain=elapsed>=duration?target:
                        (int)(initial+((long)target-initial)*elapsed/duration);
                    AudioRequest request=audioRequests.get(channel);
                    if(request!=null){request.gain=gain;request.pan=pan;}
                    applyVolume(owner,gain,pan);levels.put(channel,gain);
                    MediaPlayer next=nextPlayers.get(channel);
                    if(next!=null)applyVolume(next,gain,pan);
                    if(elapsed>=duration){audioFades.remove(channel);return;}
                }catch(Exception failure){
                    audioFades.remove(channel);setMediaError("audio fade failed: "+failure);return;
                }
            }
            audioFadeExecutor.schedule(this,Math.min(20,Math.max(1,duration-elapsed)),
                java.util.concurrent.TimeUnit.MILLISECONDS);
        }},0,java.util.concurrent.TimeUnit.MILLISECONDS);
    }

    private static void observeAudio(final String channel, final MediaPlayer owner) {
        owner.setOnCompletionListener(new MediaPlayer.OnCompletionListener(){
            @Override public void onCompletion(MediaPlayer completed){
                synchronized(GameBridge.class){
                    if(players.get(channel)==owner){
                        audioCompletion.put(channel,true);
                        if(channel.equals("voice"))wakeGame();
                    }
                }
            }
        });
        owner.setOnErrorListener(new MediaPlayer.OnErrorListener() {
            @Override public boolean onError(MediaPlayer failed, int what, int extra) {
                synchronized (GameBridge.class) {
                    AudioRequest request=audioRequests.get(channel);
                    if(request!=null&&(request.player==owner||request.next==owner))
                        failAudio(request,"audio decoding failed on "+channel+": "+what+"/"+extra);
                }
                return true;
            }
        });
    }

    private static void promoteAudio(String channel, MediaPlayer previous, MediaPlayer next) {
        AudioRequest request=audioRequests.get(channel);
        if(request!=null&&request.player==previous&&request.next==next){
            MediaSourceRegistry.Lease previousSource=request.source;
            request.source=request.nextSource;
            request.nextSource=null;
            request.player=next;
            request.next=null;
            request.mainPrepared=true;
            audioSourcePaths.put(channel,request.source.path());
            if(previousSource!=null)previousSource.close();
        }
        players.put(channel, next);
        nextPlayers.remove(channel);
        audioLifecycle.transfer(previous, next);
        previous.release();
    }

    private static MediaPlayer currentAudio(String channel) {
        MediaPlayer current = players.get(channel), next = nextPlayers.get(channel);
        if (current != null && next != null && !current.isPlaying() && next.isPlaying()) {
            promoteAudio(channel, current, next);
            return next;
        }
        return current;
    }

    public static int[] pspDisplaySnapshot(){return PspDisplayClock.snapshot();}
    public static void requestPspFrameRate(boolean enabled) { PspFrameRate.request(enabled); }
    public static synchronized void pause() {
        PspFrameRate.foreground(false);
        PspDisplayClock.active(false);
        MovieTextures.pause();
        modalDialogs.foreground(false); hideDialog();
        if (audioLifecycle.isBackground()) return;
        try {
            for (String channel : new ArrayList<String>(players.keySet())) currentAudio(channel);
            audioLifecycle.background();
            videoPaused = video != null && video.isPlaying();
            if (videoPaused) video.pause();
        } catch (RuntimeException error) { setMediaError("media suspension failed: " + error); close(); }
    }
    public static synchronized void resume() {
        PspFrameRate.foreground(true);
        PspDisplayClock.active(true);
        MovieTextures.resume();
        modalDialogs.foreground(true); scheduleDialog();
        if (!audioLifecycle.isBackground()) return;
        try {
            audioLifecycle.foreground();
            if (videoPaused && video != null) video.start();
        } catch (RuntimeException error) { setMediaError("media resume failed: " + error); close(); }
        videoPaused = false;
    }
    public static synchronized void close() {
        PspFrameRate.close();
        PspDisplayClock.active(false);
        GameWindowCommands.reset();
        if(clipboard!=null&&clipboardListener!=null)clipboard.removePrimaryClipChangedListener(clipboardListener);
        clipboardListener=null;
        modalDialogs.close(); hideDialog();
        for(String channel:new ArrayList<String>(audioRequests.keySet()))retireAudio(channel);
        nextPlayers.clear(); levels.clear();audioFades.clear();
        players.clear();audioCompletion.clear();audioSourcePaths.clear();
        audioLifecycle.reset();
        MediaSourceRegistry.clear();
        closeVideo();
        fileMode=false;
        fileRoot=null;
        tree=null;
        rootId=null;
        pcFont=null;
    }
}
