"""Disposable import libraries for the installed ANGLE ES3 test runtime."""
from pathlib import Path
import re
import subprocess
import shutil

ANGLE = Path(r"C:\Users\jingyue\AppData\Local\360ChromeX\Chrome\Application\22.3.3065.64")
NDK_INCLUDE = Path(r"D:\AndroidSDK-recovered\ndk\28.2.13676358\toolchains\llvm\prebuilt\windows-x86_64\sysroot\usr\include")


def import_libraries(folder, environment):
    tools = Path(environment["VCTOOLSINSTALLDIR"]) / "bin/Hostx64/x64"
    libraries = []
    for name in ("libEGL", "libGLESv2"):
        result = subprocess.run([str(tools / "dumpbin.exe"), "/nologo", "/exports", str(ANGLE / (name + ".dll"))],
                                capture_output=True, check=True, env=environment)
        exports = re.findall(r"^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\w+)\s*$", result.stdout.decode("ascii"), re.M)
        definition = folder / (name + ".def")
        definition.write_text("LIBRARY " + name + ".dll\nEXPORTS\n" + "\n".join(exports) + "\n", encoding="ascii")
        library = folder / (name + ".lib")
        subprocess.run([str(tools / "lib.exe"), "/nologo", "/machine:x64", "/def:" + str(definition), "/out:" + str(library)],
                       check=True, capture_output=True, env=environment)
        libraries.append(library)
    return libraries


def include_headers(folder):
    include = folder / "include"
    for name in ("EGL", "GLES2", "GLES3", "KHR"):
        shutil.copytree(NDK_INCLUDE / name, include / name, dirs_exist_ok=True)
    return include
