"""Automated PE import-table & subsystem gate for Markpad native builds.

Verifies:
  1. Target PE subsystem <= 5.01 (x86 WinXP SP3) or <= 5.02 / 6.01 (x64 WinXP x64 / Win7+).
  2. Static DLL imports come strictly from the WinXP/Win7 OS-shipped allowlist (zero UCRT,
     zero libwinpthread, zero Direct2D/DirectWrite static imports, zero WebView2/Electron).
  3. Zero Win7+/Win8+/Win10+-only kernel32/user32/gdi32 static symbol imports on WinXP builds.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


def find_objdump() -> str:
    env = os.environ.get("MP_OBJDUMP")
    if env and Path(env).is_file():
        return env
    found = shutil.which("objdump")
    if found:
        return found
    default_tdm = r"C:\dev\TDM-GCC-64\bin\objdump.exe"
    if Path(default_tdm).is_file():
        return default_tdm
    raise FileNotFoundError(
        "objdump not found in MP_OBJDUMP, on PATH, or at C:\\dev\\TDM-GCC-64\\bin\\objdump.exe"
    )

ALLOWED_XP_DLLS = {
    "kernel32.dll",
    "user32.dll",
    "gdi32.dll",
    "usp10.dll",
    "comdlg32.dll",
    "comctl32.dll",
    "shell32.dll",
    "ole32.dll",
    "advapi32.dll",
    "imm32.dll",
    "msvcrt.dll",
    "shlwapi.dll",
    "msimg32.dll",
}

# Symbols absent on Windows XP SP3 (must be dynamically loaded via GetProcAddress if used).
FORBIDDEN_XP_SYMBOLS = {
    "GetTickCount64",
    "InitializeSRWLock",
    "AcquireSRWLockExclusive",
    "ReleaseSRWLockExclusive",
    "AcquireSRWLockShared",
    "ReleaseSRWLockShared",
    "InitializeConditionVariable",
    "SleepConditionVariableCS",
    "SleepConditionVariableSRW",
    "WakeConditionVariable",
    "WakeAllConditionVariable",
    "InitOnceExecuteOnce",
    "WaitOnAddress",
    "WakeByAddressSingle",
    "WakeByAddressAll",
    "GetSystemTimePreciseAsFileTime",
    "SetProcessDPIAware",
    "SetProcessDpiAwarenessContext",
    "GetDpiForWindow",
    "GetDpiForSystem",
    "DwmSetWindowAttribute",
    "SHGetKnownFolderPath",
    "CompareStringEx",
    "LCMapStringEx",
    "GetLocaleInfoEx",
    "GetFileInformationByHandleEx",
    "CancelIoEx",
    "TryAcquireSRWLockExclusive",
    "TryAcquireSRWLockShared",
    "SetThreadErrorMode",
    "K32GetProcessMemoryInfo",
}


def inspect_pe(exe_path: Path, max_major: int, max_minor: int, check_xp_syms: bool) -> list[str]:
    proc = subprocess.run([find_objdump(), "-p", str(exe_path)], capture_output=True, text=True, check=True)
    text = proc.stdout
    errors: list[str] = []

    maj_m = re.search(r"MajorSubsystemVersion\s+(\d+)", text)
    min_m = re.search(r"MinorSubsystemVersion\s+(\d+)", text)
    if not maj_m or not min_m:
        errors.append("Could not read PE Major/MinorSubsystemVersion")
    else:
        maj, minor = int(maj_m.group(1)), int(min_m.group(1))
        if (maj, minor) > (max_major, max_minor):
            errors.append(f"PE Subsystem {maj}.{minor:02d} exceeds target {max_major}.{max_minor:02d}")

    dlls: list[str] = []
    cur_dll = None
    for line in text.splitlines():
        m = re.match(r"\s*DLL Name:\s*(\S+)", line)
        if m:
            cur_dll = m.group(1).lower()
            dlls.append(cur_dll)
            if cur_dll not in ALLOWED_XP_DLLS:
                errors.append(f"Disallowed static DLL import: {m.group(1)}")
            continue
        if cur_dll:
            sm = re.match(r"\s+[0-9a-fA-F]+\s+\d+\s+([A-Za-z0-9_@?]+)", line)
            if sm:
                sym = sm.group(1)
                if cur_dll == "gdi32.dll" and sym.startswith("Script"):
                    errors.append(
                        f"Win8+-only Uniscribe forward in gdi32.dll: {sym} (link -lusp10 BEFORE -lgdi32 for WinXP/Win7)"
                    )
                if check_xp_syms and sym in FORBIDDEN_XP_SYMBOLS:
                    errors.append(f"WinVista/7/10-only static symbol in {cur_dll}: {sym}")

    size_bytes = exe_path.stat().st_size
    print(f"[PE-GATE] {exe_path.name}: {size_bytes:,} bytes ({size_bytes / 1024:.1f} KiB) | DLLs: {', '.join(sorted(set(dlls)))}")
    if maj_m and min_m:
        print(f"          Subsystem: {maj_m.group(1)}.{int(min_m.group(1)):02d}")
    return errors


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: python -B native/scripts/check_pe_imports.py <exe> [--target xp|win7]")
        return 2
    exe = Path(sys.argv[1])
    target = "xp"
    if len(sys.argv) >= 4 and sys.argv[2] == "--target":
        target = sys.argv[3].lower()
    if target == "xp":
        errs = inspect_pe(exe, 5, 1, check_xp_syms=True)
    elif target == "xp64":
        errs = inspect_pe(exe, 5, 2, check_xp_syms=True)
    elif target == "win7":
        errs = inspect_pe(exe, 6, 1, check_xp_syms=False)
    else:
        print(f"Unknown --target '{target}'. Expected one of: xp, xp64, win7.")
        return 2
    if errs:
        for e in errs:
            print(f"  [FAIL] {e}")
        return 1
    print("  [PASS] PE import-table & subsystem gate passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
