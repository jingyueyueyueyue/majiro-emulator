"""Real desktop allocation transport for target-policy tests, not a PSP oracle."""
from __future__ import annotations
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import shutil
import tempfile


def allocation_unit(directory):
    if os.name != "nt": return os.statvfs(directory).f_frsize
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    sectors, size, free, total = (wintypes.DWORD() for _ in range(4))
    volume = Path(directory).resolve().anchor
    if not kernel.GetDiskFreeSpaceW(volume, ctypes.byref(sectors), ctypes.byref(size), ctypes.byref(free), ctypes.byref(total)):
        raise ctypes.WinError(ctypes.get_last_error())
    return sectors.value*size.value


def allocated_bytes(path):
    if os.name != "nt": return path.stat().st_blocks*512
    class Standard(ctypes.Structure):
        _fields_ = [("allocation", ctypes.c_longlong), ("length", ctypes.c_longlong),
                    ("links", wintypes.DWORD), ("deleted", ctypes.c_ubyte), ("directory", ctypes.c_ubyte)]
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                  wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.GetFileInformationByHandleEx.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel.CreateFileW(str(path), 0x80, 3, None, 3, 0, None)
    if handle == ctypes.c_void_p(-1).value: raise ctypes.WinError(ctypes.get_last_error())
    try:
        value = Standard()
        if not kernel.GetFileInformationByHandleEx(handle, 1, ctypes.byref(value), ctypes.sizeof(value)):
            raise ctypes.WinError(ctypes.get_last_error())
        return value.allocation
    finally: kernel.CloseHandle(handle)


def probe(directory, request, evidence=None):
    rows = request.split("\n")
    if rows[0] != "psp_allocation_probe": raise ValueError("Unexpected allocation command")
    lengths = [int(value) for value in rows[1:]]
    if not lengths or any(n <= 0 for n in lengths) or sum(lengths) > 32*1024*1024:
        raise ValueError("Allocation plan bound")
    directory = Path(directory).resolve(); unit = allocation_unit(directory)
    free = shutil.disk_usage(directory).free//unit
    required = sum((n+unit-1)//unit for n in lengths)+1
    if free < required: return f"OK insufficient {unit} {free} {required} 0"
    temporary = Path(tempfile.mkdtemp(prefix="psp-allocation-", suffix=".probe", dir=directory))
    allocated = 1
    try:
        for n, size in enumerate(lengths):
            path = temporary/("part_"+str(n)+".tmp")
            with path.open("wb") as stream:
                left = size
                while left:
                    data = os.urandom(min(left,16384)); stream.write(data); left -= len(data)
                stream.flush(); os.fsync(stream.fileno())
            actual = allocated_bytes(path)
            if actual < size: raise ValueError("Probe is sparse, resident or compressed")
            allocated += (actual+unit-1)//unit
        required = max(required, allocated)
    finally:
        for path in temporary.iterdir(): path.unlink()
        temporary.rmdir()
    if evidence is not None:
        evidence.append({"unit": unit, "free_clusters": free, "required_clusters": required,
                         "allocated_clusters": allocated, "file_lengths": lengths, "cleaned": not temporary.exists()})
    return f"OK allocated {unit} {free} {required} {allocated}"
