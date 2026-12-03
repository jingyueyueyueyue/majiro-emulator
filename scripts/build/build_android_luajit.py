"""Build pinned ARM64 GC64 LuaJIT; reuse only a matching metadata receipt."""
from __future__ import annotations
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "convert"))
from port_common import ROOT, archive_dir, atomic_bytes, read_json, write_json

REVISION = "b82d612fe6d4d9901e63cb9fb9d7ddd201b03180"


def file_metadata(path):
    status=Path(path).stat()
    return {"size":status.st_size,"mtime_ns":status.st_mtime_ns}


def build():
    source = ROOT / "references/player/LuaJIT"
    if not source.exists():
        subprocess.run(["git", "clone", "https://github.com/LuaJIT/LuaJIT.git", str(source)], check=True)
        subprocess.run(["git", "-C", str(source), "checkout", "--detach", REVISION], check=True)
    actual = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
    if actual != REVISION:
        raise ValueError("LuaJIT revision differs from the pinned build input")
    sdk = Path(read_json(ROOT / "reports/android_toolchain.json")["sdk"])
    compiler = sdk / "ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin"
    inputs = {p.relative_to(source).as_posix(): file_metadata(p) for p in source.rglob("*")
              if p.is_file() and ".git" not in p.relative_to(source).parts}
    build_script=file_metadata(Path(__file__))
    receipt = ROOT / "reports/android_luajit_build.json"
    target = ROOT / "resources/player/android/arm64-v8a/libluajit.a"
    if receipt.is_file() and target.is_file():
        old = read_json(receipt)
        if (old.get("input_snapshot")==inputs and old.get("library_metadata")==file_metadata(target)
                and old.get("build_script_metadata")==build_script and old.get("revision")==REVISION and old.get("gc64") is True):
            return source / "src", target
    evidence = archive_dir("android_luajit_build")
    work = evidence / "source"
    shutil.copytree(source, work, ignore=shutil.ignore_patterns(".git"))
    def msys(path):
        value = Path(path).as_posix()
        return "/" + value[0].lower() + value[2:] if len(value) > 1 and value[1] == ":" else value
    environment = os.environ.copy()
    environment["PATH"] = r"C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + environment["PATH"]
    args = [r"C:\msys64\usr\bin\make.exe", "-j6", "BUILDMODE=static", "TARGET_SYS=Linux",
            "HOST_CC=/mingw64/bin/gcc", "CC=" + msys(compiler / "clang.exe") + " --target=aarch64-linux-android26",
            "TARGET_AR=" + msys(compiler / "llvm-ar.exe") + " rcus",
            "TARGET_STRIP=" + msys(compiler / "llvm-strip.exe"),
            "XCFLAGS=-DLUAJIT_ENABLE_GC64 -fPIC -fvisibility=hidden", "libluajit.a"]
    result = subprocess.run(args, cwd=work / "src", env=environment, capture_output=True)
    (evidence / "build.log").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError("LuaJIT build failed: " + str(evidence / "build.log"))
    atomic_bytes(target, (work / "src/libluajit.a").read_bytes())
    final_inputs={p.relative_to(source).as_posix():file_metadata(p) for p in source.rglob("*")
                  if p.is_file() and ".git" not in p.relative_to(source).parts}
    if final_inputs!=inputs or file_metadata(Path(__file__))!=build_script:
        raise RuntimeError("LuaJIT source inputs changed during compilation")
    write_json(receipt, {"status": "cross_compiled", "revision": REVISION, "gc64": True,
                        "library_metadata":file_metadata(target), "input_snapshot":inputs,
                        "build_script_metadata":build_script,
                        "library": str(target), "evidence": str(evidence), "device_verified": False})
    return source / "src", target


if __name__ == "__main__":
    print(build())
