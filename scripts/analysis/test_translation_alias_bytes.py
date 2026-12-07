"""Check formal Ruri aliases through native strings, live text and history raster."""
from collections import Counter
from datetime import datetime
import argparse
import importlib
import json
from pathlib import Path
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = next(p for p in ROOT.parents if (p / "games/MajiroGames/RURINOKASANE").is_dir())
METADATA = WORKSPACE / "games/MajiroGames/RURINOKASANE/patches/majiro_metadata.lua"


def exercise(flavor, strings_path):
    lua = importlib.import_module("lupa." + flavor).LuaRuntime(encoding=None)
    def module(name):
        return lua.execute((ROOT / "player/runtime" / name).read_bytes())
    metadata = lua.execute(METADATA.read_bytes())
    localization = module("majiro_localization.lua")[b"new"](
        metadata[b"display"], lambda text: text.decode("utf8").encode("cp932"))
    strings = lua.execute(strings_path.read_bytes())
    options = lua.table()
    options[b"cp932"] = localization[b"cp932"]
    options[b"display_text"] = localization[b"display"]
    options[b"now"] = lambda: 0
    providers, state = lua.table(), lua.table()
    installed = strings[b"install"](lambda name, fn: providers.__setitem__(name, fn), state, options)
    translation = module("majiro_translation.lua")
    options[b"display_bytes"] = lua.eval(b"function(tool,options)return function(text)"
        b"return tool.display_bytes(text,options.cp932)end end")(translation, options)
    aliases = sorted((key, value) for key, value in metadata[b"display"][b"characters"].items()
                     if ord(key.decode("utf8")) >= 0xF0000)
    failures = []
    for alias, character in aliases:
        expected = localization[b"cp932"](alias)
        actual = options[b"cp932"](alias)
        if actual != expected or len(actual) != 2:
            failures.append({"character": character.decode("utf8"), "expected_hex": expected.hex(),
                             "actual_hex": actual.hex(), "advance_before_or_after": len(actual) * 12})
    occurrences = Counter()
    values = []
    for record in metadata[b"scripts"].values():
        for entries in record[b"text_replacements"].values():
            for entry in entries.values():
                value = entry[b"value"]
                for alias, character in aliases:
                    occurrences[character.decode("utf8")] += value.count(alias)
                values.append(value)
    # Use unchanged production text and history entry points, including the
    # native_encoder wrapper installed by majiro_strings.install in player boot.
    requests = []
    options[b"graphics"] = lambda request: requests.append(request) or b"OK"
    emitted = []
    def emit(vm, name, args, continuation):
        emitted.append(continuation)
    _, console = module("majiro_console.lua")[b"install"](
        lambda name, fn: providers.__setitem__(name, fn), state, options, emit)
    c = state[b"console"]
    lua.eval(b"function(c)c.visible=true;c.configuration={1,0,0,20000,1000};"
             b"c.font_spec={'font',24,12,38};c.history_bytes=0 end")(c)
    state[b"progress"] = lua.table_from({b"read": lua.table()})
    state[b"settings"] = lua.table()
    state[b"reading_positions"] = lua.table()
    state[b"present_requested"] = 0
    text = module("majiro_text.lua")[b"install"](state, options, emit, providers)
    vm = lua.eval(b"function()local f={index=2,script={name='alias.mjo'}};"
                  b"return{current_offset=1042,frame=function()return f end}end")()
    all_aliases = b"".join(alias for alias, _ in aliases)
    state[b"text_buffer"] = all_aliases
    text[b"execute"](vm, b"proc", None)
    live_request = requests[-1].split(b"\n", 3)
    live_steps = list(map(int, live_request[2].split()))
    expected_text = b"".join(character for _, character in aliases)
    assert live_request[3] == expected_text, "display alias projection changed"
    live_width = c[b"x"]
    text[b"execute"](vm, b"ctrl", b"p")
    history_bytes = c[b"history"][1][b"bytes"]
    requests.clear()
    providers[b"$console_redraw"](vm, lua.table_from([-1]), False)
    console[b"redraw"](vm, emitted[-1])
    history_steps = list(map(int, requests[-1].split(b"\n", 3)[2].split()))
    restored = module("majiro_codec.lua")[b"decode"](
        module("majiro_codec.lua")[b"encode"](lua.table_from({b"text": all_aliases})))[b"text"]
    rebuilt = b"".join(installed[b"slice"](restored, i, 1) for i in range(len(aliases)))
    assert restored == all_aliases == rebuilt, "portable save or slicing changed alias identities"
    # Check every formal substitution, not only the reported sentence.
    bad_values = sum(options[b"cp932"](v) != localization[b"cp932"](v) for v in values)
    passed = not failures and not bad_values and live_steps == history_steps == [24] * len(aliases)
    assert history_bytes == sum(1 if s == 12 else 2 for s in live_steps)
    return {"runtime": flavor, "status": "passed" if passed else "failed", "aliases": len(aliases),
            "affected_occurrences": sum(occurrences.values()), "occurrences_by_character": dict(occurrences),
            "formal_substitutions_checked": len(values), "incorrect_substitutions": bad_values,
            "live_width": live_width, "expected_live_width": len(aliases) * 24,
            "history_bytes": history_bytes, "history_redraw_matches_live": live_steps == history_steps,
            "portable_save_and_slicing_preserved": True, "failures": failures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strings", type=Path, default=ROOT / "player/runtime/majiro_strings.lua")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    stamp = datetime.now(ZoneInfo("Asia/Shanghai"))
    folder = WORKSPACE / "archive" / stamp.strftime("%Y-%m/%Y%m%d_%H%M%S_ruri_alias_checks")
    output = args.output or folder / "report.json"
    rows = [exercise(flavor, args.strings) for flavor in ("lua51", "luajit21")]
    report = {"status": "passed" if all(r["status"] == "passed" for r in rows) else "failed",
              "timestamp": stamp.isoformat(), "strings": str(args.strings), "checks": rows}
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, ensure_ascii=True, indent=2) + "\n", encoding="utf8")
    print(json.dumps({"status": report["status"], "output": str(output),
                      "runtimes": [{k: row[k] for k in ("runtime", "aliases", "affected_occurrences",
                          "formal_substitutions_checked", "incorrect_substitutions", "live_width")}
                          for row in rows]}, ensure_ascii=True))
    return int(report["status"] != "passed")


if __name__ == "__main__":
    raise SystemExit(main())
