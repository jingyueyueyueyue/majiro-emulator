package org.majiro.player;

import android.content.Context;
import android.media.MediaPlayer;
import android.net.Uri;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileOutputStream;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Set;

public final class Stage27MediaOptimizationChecks {
    static int checks;
    static void check(boolean value, String why) {
        ++checks;
        if (!value) throw new AssertionError(why);
    }
    static void waitFor(Condition condition, String why) throws Exception {
        long deadline = System.nanoTime() + 3000000000L;
        while (System.nanoTime() < deadline) {
            if (condition.ready()) return;
            Thread.sleep(5);
        }
        throw new AssertionError(why);
    }
    interface Condition { boolean ready(); }

    static long cacheChecks(File root) throws Exception {
        MediaCache.configure(root, "media", 4096, 2);
        byte[] a = new byte[2000], b = new byte[2000], c = new byte[1000];
        a[0] = 1; b[0] = 2; c[0] = 3;
        File first = MediaCache.materialize(root, "media", "a.ogg", a);
        File second = MediaCache.materialize(root, "media", "b.ogg", b);
        check(MediaCache.isValid(first, a.length), "cache first valid");
        long before = MediaCache.evictionCount();
        File third = MediaCache.materialize(root, "media", "c.ogg", c);
        check(first.isFile() && !second.exists() && third.isFile(), "cache is not access ordered");
        check(MediaCache.evictionCount() > before, "cache eviction not counted");
        check(MediaCache.trackedBytes() <= 4096, "cache byte bound exceeded");
        MediaCache.configure(root, "private-fonts", 1024, 1);
        byte[] firstFont = new byte[600], secondFont = new byte[600];
        secondFont[0] = 1;
        File font = MediaCache.materialize(root, "private-fonts", "a.font", firstFont);
        File newer = MediaCache.materialize(root, "private-fonts", "b.font", secondFont);
        check(!font.exists() && newer.isFile(), "private font LRU missing");
        MediaCache.configure(root, "media", 100, 2);
        try {
            MediaCache.materialize(root, "media", "oversize.ogg", new byte[101]);
            throw new AssertionError("oversize cache entry accepted");
        } catch (java.io.IOException expected) { ++checks; }
        return MediaCache.evictionCount();
    }

    static void sourceChecks(File root) throws Exception {
        Context context = new Context();
        ParcelFileDescriptor archive = new ParcelFileDescriptor(10, 4096);
        String path = MediaSourceRegistry.region(root, "voice.ogg", archive, 512, 1024, 4096);
        check(MediaSourceRegistry.managedPath(path) && MediaSourceRegistry.valid(path, 4096),
            "archive native path ABI invalid");
        MediaSourceRegistry.Lease lease = MediaSourceRegistry.acquire(path);
        MediaPlayer player = new MediaPlayer();
        lease.set(player, context);
        check(player.regionCalls == 1 && player.uriCalls == 0 && player.pathCalls == 0,
            "archive did not use descriptor region");
        check(player.offset == 512 && player.length == 1024, "archive range changed");
        check(!archive.closed && ParcelFileDescriptor.duplicatesClosed > 0,
            "descriptor lifetime not scoped");
        lease.close();
        check(!archive.closed, "unregistered live source disposed early");

        Uri uri = Uri.parse("content://docs/loop.ogg");
        ParcelFileDescriptor looseDescriptor = new ParcelFileDescriptor(11, 777);
        String loose = MediaSourceRegistry.loose(context, root, uri, null, looseDescriptor, 777);
        MediaSourceRegistry.Lease looseLease = MediaSourceRegistry.acquire(loose);
        MediaPlayer loosePlayer = new MediaPlayer();
        looseLease.set(loosePlayer, context);
        check(loosePlayer.uriCalls == 1 && loosePlayer.regionCalls == 0 && loosePlayer.pathCalls == 0,
            "loose document did not use URI");
        check(MediaSourceRegistry.valid(loose, 777), "loose native size invalid");
        looseLease.close();

        File looseFile = new File(root, "plain.ogg");
        try (FileOutputStream output = new FileOutputStream(looseFile)) { output.write(new byte[55]); }
        String plain = MediaSourceRegistry.loose(context, root, Uri.fromFile(looseFile),
            looseFile.getAbsolutePath(), null, 55);
        MediaSourceRegistry.Lease plainLease = MediaSourceRegistry.acquire(plain);
        MediaPlayer plainPlayer = new MediaPlayer();
        plainLease.set(plainPlayer, context);
        check(plainPlayer.uriCalls == 1 && MediaSourceRegistry.valid(plain, 55),
            "loose file did not retain URI/native path semantics");
        plainLease.close();

        MediaSourceRegistry.Lease pinned = MediaSourceRegistry.acquire(path);
        for (int i = 0; i < 70; ++i) {
            ParcelFileDescriptor descriptor = new ParcelFileDescriptor(100 + i, 1000 + i);
            MediaSourceRegistry.region(root, "voice" + i + ".ogg", descriptor, 0, 100, 1000 + i);
        }
        check(!archive.closed, "LRU disposed a leased archive descriptor");
        pinned.close();
        MediaSourceRegistry.clear();
        check(archive.closed && looseDescriptor.closed, "registry clear leaked descriptors");
        check(MediaSourceRegistry.registeredCount() == 0, "registry clear retained entries");
        player.release();
        loosePlayer.release();
        plainPlayer.release();
    }

    static void frameChecks() {
        int[] packed = {1, 1, 1, 0x01020304};
        MovieFrame frame = MovieFrame.packedOwned(packed);
        check(frame.arrayReadOnly() == packed && frame.arrayReadOnly() == packed,
            "movie snapshot cloned its packed array");
        MovieReceipts receipts = new MovieReceipts();
        MovieReceipts.Receipt receipt = receipts.begin();
        receipts.publishRetained(receipt, frame);
        int token = receipts.acquire(receipt.generation, 0);
        check(token > 0 && receipts.frameReadOnly(token) == packed, "lease changed immutable storage");
        int[] external = receipts.frame(token);
        check(external != packed && external[3] == packed[3], "public lease copy contract changed");
        receipts.released(receipt);
        check(receipts.frameInfo(token)[2] == 1, "frame lease did not survive close");
        receipts.release(receipt.generation, token);
        receipts.forget(receipt.generation);
        frame.release();
    }

    static long shaderChecks() throws Exception {
        long before = MovieShaderCache.compilations();
        EGLDisplay display = new EGLDisplay(1);
        EGLContext context = new EGLContext(2);
        MovieShaderCache.Program first = MovieShaderCache.acquire(display, context, 7);
        MovieShaderCache.Program second = MovieShaderCache.acquire(display, context, 7);
        check(first == second && MovieShaderCache.compilations() == before + 1,
            "same EGL context recompiled its program");
        MovieShaderCache.Program other = MovieShaderCache.acquire(display, new EGLContext(3), 7);
        check(other != first && MovieShaderCache.compilations() == before + 2,
            "distinct EGL contexts incorrectly share a program");
        long firstThree = MovieShaderCache.compilations() - before;
        // Same numeric handles, and the old GL program is still reported valid.
        check(android.opengl.GLES20.glIsProgram(other.id), "fixture must retain old program id");
        MovieShaderCache.Program rebuilt = MovieShaderCache.acquire(display, new EGLContext(3), 9);
        check(rebuilt != other && rebuilt.id != other.id, "recycled EGL handles reused a stale shader");
        check(MovieShaderCache.acquire(display, new EGLContext(3), 9) == rebuilt,
            "stable replacement context missed its program");
        MovieShaderCache.Program uncached = MovieShaderCache.acquire(display, new EGLContext(3), 0);
        check(uncached != rebuilt && MovieShaderCache.acquire(display, new EGLContext(3), 0) != uncached,
            "unknown share epoch reused a program");
        check(MovieShaderCache.acquire(display, new EGLContext(3), 9) == rebuilt,
            "uncached fallback evicted a valid shared program");
        android.opengl.GLES20.glDeleteProgram(rebuilt.id);
        check(MovieShaderCache.acquire(display, new EGLContext(3), 9) != rebuilt,
            "deleted program reused in the same share epoch");
        return firstThree;
    }

    static void audioChecks() throws Exception {
        GameBridge.context = new Context();
        GameBridge.audio("play", "music", "intro.ogg", "loop.ogg", true,
            700, 250, 0, 40, false);
        MediaPlayer intro = GameBridge.players.get("music"), loop = GameBridge.nextPlayers.get("music");
        check(intro.asyncCalls == 1 && loop.asyncCalls == 1 && intro.starts == 0,
            "audio prepared synchronously or started early");
        check(GameBridge.audio("playing", "music", "", "", false, 0, 0, 0, 0, false),
            "pending preparation is not active");
        intro.firePrepared();
        check(intro.nextMedia == null && intro.starts == 0, "intro bypassed loop preparation");
        loop.firePrepared();
        check(intro.nextMedia == loop && intro.seekTo == 40 && intro.starts == 0,
            "prepared intro did not seek before pending start");
        intro.fireSeek();
        check(intro.starts == 1 && intro.playing, "seek completion did not start restored audio");
        check(Math.abs(intro.left - .6825f) < .0001 && Math.abs(intro.right - .7f) < .0001,
            "initial pan/volume lost during preparation");

        GameBridge.audio("play", "voice", "voice.ogg", "", false, 1000, 0, 0, 0, false);
        MediaPlayer voice = GameBridge.players.get("voice");
        check(GameBridge.audio("pause", "voice", "", "", false, 0, 0, 0, 0, false), "pending pause rejected");
        check(GameBridge.audio("resume", "voice", "", "", false, 0, 0, 0, 0, false), "pending resume rejected");
        check(voice.starts == 0, "pending resume started an unprepared player");
        voice.firePrepared();
        check(voice.starts == 1 && voice.playing, "pending resume lost prepared start");

        GameBridge.audio("play", "sound", "restore.ogg", "", false, 1000, 0, 0, 15, true);
        MediaPlayer restored = GameBridge.players.get("sound");
        restored.firePrepared(); restored.fireSeek();
        check(restored.starts == 0 && GameBridge.audio("playing", "sound", "", "", false, 0, 0, 0, 0, false),
            "paused restore started or became inactive");
        GameBridge.audio("resume", "sound", "", "", false, 0, 0, 0, 0, false);
        check(restored.starts == 1, "paused restore did not resume");

        GameBridge.audio("play", "sound2", "background.ogg", "", false, 1000, 0, 0, 0, false);
        MediaPlayer background = GameBridge.players.get("sound2");
        GameBridge.audioLifecycle.background();
        background.firePrepared();
        check(background.starts == 0 && GameBridge.audioLifecycle.active("sound2"),
            "background preparation started audio or lost activity");
        GameBridge.audioLifecycle.foreground();
        check(background.starts == 1, "foreground did not release pending background start");

        GameBridge.audio("play", "sound3", "old.ogg", "old-loop.ogg", true,
            1000, 0, 0, 0, false);
        MediaPlayer old = GameBridge.players.get("sound3"), oldLoop = GameBridge.nextPlayers.get("sound3");
        GameBridge.audio("stop", "sound3", "", "", false, 0, 0, 0, 0, false);
        old.firePrepared(); oldLoop.firePrepared(); old.fireSeek();
        check(old.released && oldLoop.released && !GameBridge.players.containsKey("sound3") && old.starts == 0,
            "stale callback revived a stopped channel");

        intro.playing = false; loop.playing = true; intro.fireCompletion();
        check(GameBridge.players.get("music") == loop && intro.released && !loop.released,
            "intro-loop promotion lost ownership");
        GameBridge.audio("fadeout", "music", "", "", false, 0, 0, 40, 0, false);
        waitFor(() -> !GameBridge.players.containsKey("music") && GameBridge.audioFades.isEmpty(),
            "scheduled fadeout did not stop music");
        check(loop.released, "fadeout leaked promoted loop");

        ArrayList<MediaPlayer> fading = new ArrayList<MediaPlayer>();
        for (int i = 0; i < 8; ++i) {
            String channel = "fade" + i;
            GameBridge.audio("play", channel, "fade.ogg", "", false, 1000, 0, 0, 0, false);
            MediaPlayer owner = GameBridge.players.get(channel);
            owner.firePrepared();
            fading.add(owner);
            GameBridge.audio("volume", channel, "", "", false, 0, 0, 60, 0, false);
        }
        waitFor(() -> GameBridge.audioFades.isEmpty(), "shared fades did not finish");
        Set<String> fadeThreads = new HashSet<String>();
        for (MediaPlayer owner : fading) for (String thread : owner.volumeThreads)
            if (thread.startsWith("majiro-audio-fade")) fadeThreads.add(thread);
        check(fadeThreads.size() == 1 && fadeThreads.contains("majiro-audio-fades"),
            "fades did not share one scheduler thread: " + fadeThreads);
        for (MediaPlayer owner : fading) check(owner.left == 0, "fade did not reach target gain");
        for (int i = 0; i < fading.size(); ++i)
            GameBridge.audio("stop", "fade" + i, "", "", false, 0, 0, 0, 0, false);
        for (String channel : new String[]{"voice", "sound", "sound2"})
            GameBridge.audio("stop", channel, "", "", false, 0, 0, 0, 0, false);
        MediaSourceRegistry.clear();
    }

    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        root.mkdirs();
        long evictions = cacheChecks(new File(root, "cache"));
        sourceChecks(new File(root, "sources"));
        frameChecks();
        long shaderCompiles = shaderChecks();
        audioChecks();
        System.out.println("{\"status\":\"passed\",\"checks\":" + checks
            + ",\"cache_evictions\":" + evictions
            + ",\"shader_compilations_for_three_acquisitions\":" + shaderCompiles
            + ",\"fade_scheduler_threads\":1,\"fade_period_ms\":20"
            + ",\"archive_region_offset\":512,\"archive_region_length\":1024"
            + ",\"movie_snapshot_array_clones\":0"
            + ",\"movie_snapshot_clone_bytes_720p_before\":" + ((1280L * 720 + 3) * 4)
            + ",\"movie_snapshot_clone_bytes_720p_after\":0}");
    }
}
