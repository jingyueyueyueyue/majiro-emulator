"""Load packaged Shiori runtime assets and run a complete offline boot/tick."""
from __future__ import annotations

from importlib import import_module
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, timestamp, write_json
from test_p0_lua_performance import BOOT_STUBS


def run(assets=None):
    if assets is None:
        workspace = next(parent for parent in ROOT.parents if (parent / "Shiori").is_dir())
        assets = workspace / "Shiori/engine-majiro/src/main/assets"
    assets = Path(assets)
    missing = {}
    for path in assets.rglob("*.lua"):
        for name in re.findall(r"(?:modules|module)\('([^']+\.lua)'\)", path.read_text(encoding="utf8")):
            if not (assets / name).is_file():
                missing.setdefault(name, []).append(str(path.relative_to(assets)))
    assert not missing, "packaged runtime dependency missing: " + repr(missing)
    report = {"status": "passed", "timestamp": timestamp(), "device_accessed": False,
              "scope": "packaged production Lua VM/syscalls plus storage/configuration/translation host fixtures",
              "assets": str(assets), "missing_static_dependencies": missing, "runtimes": {}, "loaded_assets": []}
    for kind in ("lua51", "luajit21"):
        records = []
        for native, backend in ((True, None), (False, "cpu")):
            lua = import_module("lupa." + kind).LuaRuntime(unpack_returned_tuples=True)
            stubs = dict(BOOT_STUBS)
            del stubs["runtime/majiro_vm.lua"]
            del stubs["runtime/majiro_syscalls.lua"]
            environment = "{}" if native else "{MAJIRO_NATIVE_VM='lua',MAJIRO_RENDER_BACKEND='cpu'}"
            stubs["runtime/player_configuration.lua"] = (
                "return {make=function()return {identity=string.rep('c',64),width=1280,height=720,environment=" + environment + "}end}")
            reads = []

            def asset(name):
                reads.append(name)
                if name in stubs:
                    return stubs[name]
                path = assets / name
                if name not in report["loaded_assets"]:
                    report["loaded_assets"].append(name)
                return path.read_text(encoding="utf8")

            lua.globals().ASSET = asset
            lua.execute("""
              local calls=0
              NATIVE_CALLS=0;REQUESTED_BACKEND=nil
              HOST={asset_text=ASSET,set_text_identity=function()end,
                monotonic_seconds=function()calls=calls+1;return calls*0.004 end,
                native_vm_run=function(vm,available)NATIVE_CALLS=NATIVE_CALLS+1;return 0 end,
                render_backend=function(name)REQUESTED_BACKEND=name;return name=='auto'and'gpu'or name end,
                script=function(name)return{name=name,main=0,functions={},code={{0,0x82c,0}}}end}
            """)
            boot = assets / "runtime/player_boot.lua"
            if "runtime/player_boot.lua" not in report["loaded_assets"]:
                report["loaded_assets"].append("runtime/player_boot.lua")
            lua.execute(boot.read_text(encoding="utf8"))
            lua.execute("PLAYER_TICK(0,{buttons=0,held_buttons=0})")
            calls = lua.globals().NATIVE_CALLS
            assert (calls > 0) == native, kind + " native toggle not wired into actual packaged VM"
            assert lua.globals().REQUESTED_BACKEND == (backend or "auto"), kind + " backend default/toggle lost"
            records.append({"native_enabled": native, "native_binding_calls": calls,
                            "requested_backend": lua.globals().REQUESTED_BACKEND,
                            "asset_requests": len(reads), "production_modules_loaded": len(set(reads) - set(stubs)),
                            "boot_and_player_tick": "passed"})
        report["runtimes"][kind] = records
        for manifest, expected in (({}, True), ({"image_directory": ""}, False),
                                   ({"image_directory": "patches/images"}, True)):
            lua.globals().MANIFEST = json.dumps(manifest)
            lua.execute("""
              IMAGE_PATCHES=nil
              HOST.text_mode=function()return 'local'end
              HOST.patch_configuration=function()return MANIFEST end
              HOST.set_image_patches=function(enabled)IMAGE_PATCHES=enabled end
            """)
            lua.execute(boot.read_text(encoding="utf8"))
            assert lua.globals().IMAGE_PATCHES is expected
    report["image_patch_directory_cases"] = 6
    folder = archive_dir("shiori_runtime_boot")
    report["evidence"] = str(folder.relative_to(ROOT))
    write_json(folder / "report.json", report)
    write_json(ROOT / "reports/shiori_runtime_boot.json", report)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return report


if __name__ == "__main__":
    run()
