"""Focused desktop checks for the stage 1/5/6 Java host helpers."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ANDROID = ROOT / "player/android/src/org/majiro/player"

STUBS = {
    "android/content/Context.java": """
package android.content;
import java.io.File;
public class Context {
 private final File root;public int fileReads;
 public Context(File root){this.root=root;root.mkdirs();}
 public File getFilesDir(){++fileReads;return root;}
 public Context getApplicationContext(){return this;}
}
""",
    "android/os/SystemClock.java": """
package android.os;
public final class SystemClock {
 public static long now=100000;
 public static long elapsedRealtime(){return now;}
}
""",
    "org/majiro/player/TranslationSettings.java": """
package org.majiro.player;
import android.content.Context;
public final class TranslationSettings {
 public static final TranslationSettings current=new TranslationSettings();
 public static int loads;
 public String mode="online",url="",key="fixture-key",model="fixture-model";
 public int context=20;
 public static TranslationSettings load(Context context){++loads;return current;}
 public static String normalizeUrl(String value){return value;}
}
""",
    "org/majiro/player/DiagnosticLog.java": """
package org.majiro.player;
public final class DiagnosticLog {
 public static final java.util.ArrayList<String> messages=new java.util.ArrayList<String>();
 public static void write(String category,String message){messages.add(category+" "+message);}
}
""",
}


def run(command: list[object], cwd: Path) -> str:
    result = subprocess.run([str(item) for item in command], cwd=cwd,
                            capture_output=True, timeout=60)
    if result.returncode:
        raise RuntimeError(f"command failed: {command}\n{result.stdout.decode('utf8', 'replace')}"
                           f"{result.stderr.decode('utf8', 'replace')}")
    return result.stdout.decode("utf8", "replace").strip()


def check_save_publication_order() -> None:
    bridge = (ANDROID / "GameBridge.java").read_text(encoding="utf8")
    start = bridge.index('if (action.equals("save_write"))')
    end = bridge.index('throw new IllegalArgumentException("unknown storage operation', start)
    block = bridge[start:end]
    assert block.count("SaveChunkIO.replace") == 2
    assert block.count("syncSaveDirectory()") == 2
    first = block.index("SaveChunkIO.replace")
    second = block.index("SaveChunkIO.replace", first + 1)
    assert block.index("syncSaveDirectory()", first) < second
    assert block.index("syncSaveDirectory()", second) < block.index('saveObjectCatalog.changed(name)')
    chunk = (ANDROID / "SaveChunkIO.java").read_text(encoding="utf8")
    replace = chunk[chunk.index("static void replace("):chunk.index("static long compact(")]
    assert replace.count("getFD().sync()") == 1
    assert "directory.force" not in replace


def main() -> int:
    check_save_publication_order()
    tools = json.loads((ROOT / "reports/android_toolchain.json").read_text(encoding="utf8"))
    java = Path(tools["java"]) / "bin"
    json_jar = ROOT / "references/player/testing-json/json-20240303.jar"
    outputs = []
    with tempfile.TemporaryDirectory(prefix="stage156_host_", dir=ROOT / "archive") as temporary:
        folder = Path(temporary)
        classes = folder / "classes"
        classes.mkdir()
        stubs = []
        for name, text in STUBS.items():
            path = folder / "src" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf8")
            stubs.append(path)
        production = [ANDROID / name for name in (
            "PatchManifest.java", "TextMode.java", "EngineFeatures.java", "GlyphCache.java", "GlyphScratch.java",
            "SaveChunkIO.java", "TranslationService.java", "TranslationCacheKeys.java")]
        fixtures = [ROOT / "scripts/tests" / name for name in (
            "Stage156HostOptimizationChecks.java", "Stage156TranslationHostChecks.java",
            "PatchManifestChecks.java", "SaveChunkIOChecks.java")]
        run([java / "javac.exe", "-encoding", "UTF-8", "-cp", json_jar,
             "-d", classes, *production, *fixtures, *stubs], folder)
        classpath = os.pathsep.join((str(classes), str(json_jar)))
        for main_class, arguments in (
            ("org.majiro.player.Stage156HostOptimizationChecks", [folder / "chunks"]),
            ("org.majiro.player.Stage156TranslationHostChecks", [folder / "translation"]),
            ("org.majiro.player.PatchManifestChecks", []),
            ("org.majiro.player.SaveChunkIOChecks", [folder / "legacy-chunks"]),
        ):
            outputs.append(run([java / "java.exe", "-cp", classpath, main_class, *arguments], folder))
    print(json.dumps({"status": "passed", "save_syncs_per_write": {"before": 3, "after": 2},
                      "device_accessed": False, "outputs": outputs}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
