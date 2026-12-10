"""Compare SUMIRE's signed sprite transparency with its original x86 blitter."""
from pathlib import Path
import argparse
import json
import struct
import sys

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = next(p for p in ROOT.parents if (p / "unified-launcher").is_dir())
sys.path.insert(0, str(ROOT / "scripts/convert"))
from port_common import archive_dir, sha256, write_json, timestamp
from native_pixels import Pixels
from test_new_graphics_abi import FunctionFixture
from recover_happy_wrapper import invoke
from importlib import import_module

EXE_SHA256 = "66206d7d9700d812b10ca60be5d2eb1f9f8f9e69d41afd89b2e3fa19b627018b"
MASK = bytes((0, 1, 2, 64, 127, 200, 254, 255))
SOURCE = bytes(v for x in range(8) for v in (11 + 29*x, 230 - 23*x, 73 + 13*x, 255))
DESTINATION = bytes(v for x in range(8) for v in (220 - 19*x, 17 + 27*x, 190 - 17*x, 255))


def original(path, anti, masked):
    fixture = FunctionFixture({"path": str(path), "exe_sha256": EXE_SHA256})
    def page(at, pixels, depth, mask=0):
        data = bytearray(0x3c)
        struct.pack_into("<3I", data, 0, 8, 1, 8*(depth//8))
        struct.pack_into("<I", data, 0x14, depth)
        struct.pack_into("<I", data, 0x20, mask)
        struct.pack_into("<I", data, 0x2c, at+0x100)
        fixture.uc.mem_write(at, bytes(data))
        fixture.uc.mem_write(at+0x100, pixels)
    page(0x10040000, MASK, 8)
    page(0x10041000, SOURCE, 32, 0x10040000 if masked else 0)
    page(0x10042000, DESTINATION, 32)
    fixture.uc.mem_write(0x10043000, struct.pack("<4i", 0, 0, 8, 1))
    # Real SUMIRE page-composition dispatcher, including mask and MMX paths.
    invoke(fixture, 0x46fff0, [0x10041000, 0x10043000, 0x10042000, 0x10043000, anti])
    return bytes(fixture.uc.mem_read(0x10042100, 32))


def run(runtime=None, output=None):
    runtime = Path(runtime or ROOT / "player/runtime")
    folder = archive_dir("sprite_negative_transparency")
    game = WORKSPACE / "games/MajiroGames/SUMIRE"
    exe = next(p for p in game.glob("*.exe") if sha256(p) == EXE_SHA256)
    cases = []
    for masked in (False, True):
        for anti in (-1, 0, 1, 127, 254, 255):
            expected = original(exe, anti, masked)
            pixels = Pixels(initialize_font=False)
            assert pixels("create 1 8 1 0") == pixels("create 2 8 1 0") == "OK"
            if masked:
                assert pixels("alpha 1 3 0") == "OK"
            for x in range(8):
                for page, raw in ((1, SOURCE), (2, DESTINATION)):
                    color = int.from_bytes(raw[x*4:x*4+3], "little")
                    assert pixels(f"fill {page} {x} 0 1 1 {color}") == "OK"
                if masked:
                    assert pixels(f"set 3 {x} 0 {MASK[x]}") == "OK"
            assert pixels(f"paste 2 1 0 0 8 1 0 0 1 1 0 {anti} 0") == "OK"
            actual = bytes(int(v) for x in range(8) for v in pixels(f"pixel 2 {x} 0").split()[1:])
            rgb = lambda raw: bytes(v for i, v in enumerate(raw) if i % 4 != 3)
            assert rgb(actual) == rgb(expected), (masked, anti, actual.hex(), expected.hex())
            cases.append({"masked": masked, "anti": anti, "rgb_matches_original": True})
    # Reproduce the tablet operation through both production Lua runtimes.
    lua_cases = []
    for flavor in ("lua51", "luajit21"):
        lua = import_module("lupa."+flavor).LuaRuntime(unpack_returned_tuples=True)
        pixels = Pixels(initialize_font=False)
        for command in ("create 276 210 72 0", "fill 276 0 0 210 72 65280", "create 285 1024 576 0"):
            assert pixels(command) == "OK"
        requests = []
        def graphics(vm, command):
            requests.append(command)
            reply = pixels(command)
            assert reply.startswith("OK"), (command, reply)
            return reply
        state, providers = lua.table(), lua.table()
        define = lua.eval("function(p)return function(n,f)p[n]=f end end")(providers)
        sprites = lua.execute((runtime / "majiro_sprites.lua").read_text("utf8"))
        sprites["install"](define, state, lua.table_from({"width":1024,"height":576,"now":lambda:0}), graphics, providers)
        state["pages"] = lua.table_from({276:{"width":210,"height":72},285:{"width":1024,"height":576}}, recursive=True)
        state["frontbuffer"] = 285
        vm = lua.table(); vm["frame"] = lambda self: None
        call = lambda name,*args: providers[name](vm,lua.table_from(args))
        handle = call("$sprite_create_ext",276)
        call("$sprite_move",handle,904,96)
        call("$sprite_tl_set",handle,-1)
        call("$sprite_paste",handle,285)
        assert requests[-1] == "paste 285 276 0 0 210 72 904 96 1 1 0 -1 1"
        assert pixels("get 285 904 96") == "OK 65280"
        assert pixels("get 285 798 96") == "OK 0"
        assert pixels("paste 285 276 0 0 210 72 904 96 1 1 0 -2 1").startswith("ERR ")
        lua_cases.append({"runtime": flavor,"tablet_operation_replayed":True,"pixels_verified":True})
    report = {"status":"passed","timestamp":timestamp(),"original_exe_sha256":EXE_SHA256,
              "cases":cases,"lua":lua_cases,"runtime":str(runtime),"evidence":str(folder),
              "scope":"original SUMIRE normal page blend RGB; exact centered tablet paste; no player saves"}
    write_json(folder / "report.json", report)
    write_json(Path(output or ROOT / "reports/sprite_negative_transparency.json"), report)
    print(json.dumps({"status":"passed","original_cases":len(cases),"lua_runtimes":len(lua_cases)}))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    run(args.runtime, args.output)
