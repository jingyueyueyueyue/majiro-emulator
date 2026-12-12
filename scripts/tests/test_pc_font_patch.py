"""Check FONTCHANGER originals through production Java, Lua provenance and saves."""
from __future__ import annotations

from datetime import datetime
from importlib import import_module
import json
from pathlib import Path
import struct
import subprocess
import sys
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = next(p for p in ROOT.parents if (p / "Shiori").is_dir())
sys.path.insert(0, str(ROOT / "scripts/convert"))
from port_common import sha256
from majiro_arc import Archive
from majiro_mjo import Script


def main():
    stamp = datetime.now(ZoneInfo("Asia/Shanghai"))
    folder = WORKSPACE / "archive" / stamp.strftime("%Y-%m/%Y%m%d_%H%M%S_pc_font_checks")
    folder.mkdir(parents=True)
    toolchain = json.loads((ROOT / "reports/android_toolchain.json").read_text("utf8"))
    java = Path(toolchain["java"]) / "bin"
    source = ROOT / "player/android/src/org/majiro/player"
    shiori = WORKSPACE / "Shiori/engine-majiro/src/main"
    from test_audio_preparation_cleanup import method
    for name in ("PcFontPatch.java", "PcFontCodec.java", "PcFontTypography.java", "PatchManifest.java",
                 "GlyphRasterizer.java", "GlyphCell.java", "GlyphCache.java", "GlyphScratch.java"):
        assert (source / name).read_bytes() == (shiori / "java/org/majiro/player" / name).read_bytes(), name
    assert (ROOT / "player/runtime/majiro_text_resources.lua").read_bytes() == (
        shiori / "assets/runtime/majiro_text_resources.lua").read_bytes()
    first = (source / "GameBridge.java").read_text("utf8")
    second = (shiori / "java/org/majiro/player/GameBridge.java").read_text("utf8")
    for signature in ("private static PatchManifest patches(", "private static byte[] readRootFile(",
        "public static byte[] glyphMask(", "public static int[] glyphs(", "public static byte[] convert(",
        "private static String displayPcFontText(", "private static Typeface resolvePcFontFace("):
        assert method(first, signature) == method(second, signature), signature
    jar = ROOT / "references/player/testing-json/json-20240303.jar"
    inputs = []
    game = WORKSPACE / "games/MajiroGames/SUMIRE"
    kiraoto = next(p for p in (WORKSPACE / "games/MajiroGames").iterdir() if "131129" in p.name)
    original = WORKSPACE / "localization/kiraoto/imported_patch/source"
    for label, directory, hook, overlay in (
        ("sumire", game, game / "hook.ini", []),
        ("kiraoto", kiraoto, original / "hook.ini", [original / "update2.arc"]),
    ):
        files = sorted(directory.glob("*.arc"), key=lambda p: p.name.lower()) + overlay
        effective = {}
        for path in files:
            if path.name == "savedata.arc":
                continue
            for member in Archive(path).members:
                if member.extension == ".mjo":
                    effective[member.name.lower()] = member
        operands, units, scripts = [], set(), []
        def decoded(raw):
            operands.append(raw)
            at = 0
            while at < len(raw):
                b = raw[at]
                size = 2 if 0x81 <= b <= 0x9f or 0xe0 <= b <= 0xfc else 1
                units.add(raw[at:at + size]);at += size
            return raw.decode("cp932")
        for member in effective.values():
            script = Script(member.name, member.read(), string_decoder=decoded)
            scripts.append({"name": member.name, "sha256": script.sha256})
        with (folder / (label + ".operands")).open("wb") as output:
            output.write(struct.pack(">I", len(operands)))
            for raw in operands:
                output.write(struct.pack(">I", len(raw)));output.write(raw)
        (folder / (label + ".units")).write_bytes(b"".join(sorted(units)))
        (folder / (label + ".ini")).write_bytes(hook.read_bytes())
        import configparser
        config = configparser.ConfigParser();config.read(hook, encoding="utf8")
        font = hook.parent / config["FONT"]["FONTFILENAME"]
        (folder / (label + ".fontpath")).write_text(str(font), encoding="utf8")
        inputs.append({"label": label, "scripts": scripts, "operands": len(operands),
                       "hook": str(hook), "hook_sha256": sha256(hook),
                       "font": str(font), "font_sha256": sha256(font)})
    def run(name, command):
        result = subprocess.run(list(map(str, command)), cwd=folder, capture_output=True, timeout=180)
        (folder / (name + ".log")).write_bytes(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(str(folder / (name + ".log")))
        return result.stdout
    classes = folder / "classes";classes.mkdir()
    run("javac", [java / "javac.exe", "-encoding", "UTF-8", "-cp", jar, "-d", classes,
        *[source / n for n in ("PcFontPatch.java", "PcFontCodec.java", "PatchManifest.java",
                               "TextCodec.java", "TextMode.java")],
        ROOT / "scripts/tests/PcFontPatchChecks.java"])
    java_report = json.loads(run("java", [java / "java.exe", "-Xmx96m", "-cp",
        str(classes) + ";" + str(jar), "org.majiro.player.PcFontPatchChecks", folder]))
    lua_rows = []
    for flavor in ("lua51", "luajit21"):
        lua = import_module("lupa." + flavor).LuaRuntime(encoding=None)
        def module(name):
            return lua.execute((ROOT / "player/runtime" / name).read_bytes())
        codec = module("majiro_codec.lua")
        for label in ("sumire", "kiraoto"):
            value = (folder / (label + ".identity")).read_bytes()
            restored = codec[b"decode"](codec[b"encode"](lua.table_from({b"text": value})))[b"text"]
            # Java and Python may choose different duplicate CP932 canonical bytes.
            # Java production encoder is verified above for all strings. Lua's
            # portable codec must preserve the exact representation without edits.
            assert restored == value
            table = java_report["games"][0 if label == "sumire" else 1]["configuration"]
            config = module("majiro_json.lua")[b"decode"](json.dumps(table).encode())
            config[b"script_layers"] = lua.table();config[b"resource_hashes"] = lua.table()
            config[b"text_adapter"] = lua.table_from({b"path": b""})
            host = lua.table()
            host[b"storage"] = lambda request: b"OK " + __import__("hashlib").sha256(request.split(b"\n", 1)[1]).hexdigest().encode()
            host[b"patch_resource_names"] = lambda: lua.table()
            resources = module("majiro_text_resources.lua")[b"new"](b"local", config, host, lambda _: None)
            resources[b"verify"](b"start.mjo", b"a" * 64, b"original", b"update2.arc")
            host[b"text_resource_names"] = lambda: lua.table_from([b"start.mjo"])
            host[b"pin_text_resource"] = lambda name: None
            sealed = []
            host[b"seal_text_resources"] = lambda: sealed.append(True)
            resources[b"preflight"]()
            assert sealed
            first = resources[b"identity"](b"source")
            config[b"pc_font_patch"][b"font_sha256"] = b"b" * 64
            changed = module("majiro_text_resources.lua")[b"new"](b"local", config, host, lambda _: None)
            assert first != changed[b"identity"](b"source"), "font change reused text identity"
            lua_rows.append({"runtime": flavor, "game": label, "portable_save": True,
                             "production_preflight": True, "font_bound_text_identity": True})
    for item in inputs:
        assert sha256(Path(item["font"])) == item["font_sha256"]
        assert sha256(Path(item["hook"])) == item["hook_sha256"]
    report = {"status": "passed", "timestamp": stamp.isoformat(), "java": java_report,
              "lua": lua_rows, "inputs": inputs, "device_accessed": False,
              "shiori_production_integration_matches": True,
              "source_sha256": {p.name: sha256(p) for p in [*source.glob("PcFont*.java"),
                  source / "PatchManifest.java", ROOT / "player/runtime/majiro_text_resources.lua"]},
              "evidence": str(folder)}
    rendered = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    (folder / "report.json").write_text(rendered, encoding="utf8")
    (ROOT / "reports/pc_font_patch_tests.json").write_text(rendered, encoding="utf8")
    print(json.dumps({"status": "passed", "checks": java_report["checks"], "lua": lua_rows,
                      "evidence": str(folder)}, ensure_ascii=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
