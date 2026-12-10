package org.majiro.player;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import org.json.JSONObject;

public final class PspSavedataChunkChecks {
    public static void main(String[] args)throws Exception {
        Path games=new java.io.File(args[0]).toPath();Path root=games.resolve("aaaaaaaaaaaaaaaaaaaaaaaa");
        Files.createDirectories(root);Files.write(root.resolve("index.mjs"),"published index".getBytes(StandardCharsets.UTF_8));
        byte[] raw=new byte[56000];Arrays.fill(raw,(byte)'2');String name=String.join("",Collections.nCopies(64,"b"))+".mjb";
        Files.write(root.resolve(name),raw);
        PspSavedataStore store=new PspSavedataStore(games.toFile(),root.toFile(),Collections.emptyMap());
        String token=new JSONObject(store.catalog()).getJSONArray("entries").getJSONObject(0).getString("id");
        String before=store.read(token,name);SaveChunkIO.replace(root.resolve(name).toFile(),SaveChunkIO.encode(raw));
        if(!before.equals(store.read(token,name))||before.length()!=56000)throw new AssertionError("PSP compressed savedata read changed");
        if(!store.read(token,"index.mjs").equals("published index"))throw new AssertionError("PSP index read changed");
        System.out.println("PASS: PSP catalog token and legacy/compacted chunk reads preserve logical bytes");
    }
}
