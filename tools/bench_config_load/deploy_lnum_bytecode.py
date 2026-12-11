#!/usr/bin/env python3
"""Compile full decrypted src with LNUM luac32 (double+int64), encrypt, deploy to E:/YZST.
Also installs official int64 liblua.dll.
"""
from __future__ import print_function
import datetime
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
DECRYPT_PY = r"E:\YZST_lua_decrypted\decrypt_yszt_lua.py"
GAME_ROOT = os.environ.get("YZST_GAME_ROOT", r"E:\YZST")
LUA_ROOT = os.environ.get("YZST_LUA_ROOT", r"E:\YZST_lua_decrypted")
SRC = os.path.join(LUA_ROOT, "src")
LUAC32 = os.environ.get(
    "LUAC32_EXE",
    os.path.abspath(os.path.join(REPO_ROOT, "..", "Lua_5_1_4", "src", "luac32.exe")))
PLAIN_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_lnum_full")
ENC_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_lnum_full_enc")
BACKUP_ROOT = os.path.join(REPO_ROOT, "build", "generated", "yzst_lnum_deploy_backup")
PYTHON = os.environ.get("PYTHON", r"E:\msys64\mingw64\bin\python.exe")
OFF_DLL = os.environ.get(
    "YZST_OFFICIAL_DLL",
    r"E:\YZST_bc_backup\liblua.dll.game_official.bak")
SKIP_COMPILE = os.environ.get("SKIP_COMPILE", "") == "1"


def ensure_dir(p):
    os.makedirs(p, exist_ok=True)


def list_lua(root):
    out = []
    for r, _, fs in os.walk(root):
        for f in fs:
            if f.lower().endswith(".lua"):
                out.append(os.path.join(r, f))
    out.sort()
    return out


def main():
    if not os.path.isfile(LUAC32):
        print("[ERROR] luac32 missing", LUAC32, file=sys.stderr)
        return 1
    if not os.path.isfile(DECRYPT_PY) or not os.path.isfile(PYTHON):
        print("[ERROR] decrypt/python missing", file=sys.stderr)
        return 1
    if not os.path.isfile(OFF_DLL):
        print("[ERROR] official dll missing", OFF_DLL, file=sys.stderr)
        return 1

    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    backup_dir = os.path.join(BACKUP_ROOT, stamp)
    ensure_dir(backup_dir)
    ensure_dir(PLAIN_OUT)

    print("=== deploy_lnum_bytecode (official int64 + LNUM bc) ===")
    print("LUAC32=", LUAC32)
    print("OFF_DLL=", OFF_DLL)
    print("PLAIN_OUT=", PLAIN_OUT)

    # DLL
    dst_dll = os.path.join(GAME_ROOT, "liblua.dll")
    if os.path.isfile(dst_dll):
        shutil.copy2(dst_dll, os.path.join(backup_dir, "liblua.dll.before"))
    try:
        shutil.copy2(OFF_DLL, dst_dll)
        print("[dll] installed official", os.path.getsize(dst_dll))
    except Exception as e:
        print("[ERROR] cannot replace liblua.dll (game running?):", e, file=sys.stderr)
        return 1

    files = list_lua(SRC)
    print("[compile] jobs", len(files))
    if not SKIP_COMPILE:
        ok = err = 0
        for i, src in enumerate(files, 1):
            rel = os.path.relpath(src, SRC)
            root, _ = os.path.splitext(rel)
            outp = os.path.join(PLAIN_OUT, root + ".luac")
            ensure_dir(os.path.dirname(outp))
            rc = subprocess.call([LUAC32, "-s", "-o", outp, src])
            if rc != 0 or not os.path.isfile(outp):
                err += 1
                if err <= 20:
                    print("[FAIL]", rel, "rc", rc)
            else:
                ok += 1
            if i % 100 == 0:
                print("  ... %d/%d ok=%d err=%d" % (i, len(files), ok, err))
        print("[compile] done ok=%d err=%d" % (ok, err))
        if ok == 0:
            return 1
    else:
        print("[compile] skipped")

    # magic check
    sample = os.path.join(PLAIN_OUT, "main.luac")
    with open(sample, "rb") as fp:
        mag = fp.read(12)
    if mag[:4] != b"\x1bLua" or mag[10:12] != b"\x08\x08":
        print("[ERROR] unexpected magic", mag.hex(), file=sys.stderr)
        return 1
    print("[compile] main magic OK", mag.hex())

    if os.path.isdir(ENC_OUT):
        shutil.rmtree(ENC_OUT)
    ensure_dir(ENC_OUT)
    rc = subprocess.call([PYTHON, DECRYPT_PY, "--encrypt-tree", PLAIN_OUT, ENC_OUT])
    if rc != 0:
        print("[ERROR] encrypt failed", file=sys.stderr)
        return 1

    plain_files = []
    for r, _, fs in os.walk(PLAIN_OUT):
        for f in fs:
            if f.lower().endswith(".luac"):
                plain_files.append(os.path.join(r, f))

    deployed = 0
    for plain in plain_files:
        rel = os.path.relpath(plain, PLAIN_OUT)
        enc = os.path.join(ENC_OUT, rel)
        if not os.path.isfile(enc):
            continue
        targets = [
            os.path.join(GAME_ROOT, "src", rel),
            os.path.join(GAME_ROOT, "config", "Patch", "src", rel),
        ]
        for tgt in targets:
            is_patch = (os.sep + "Patch" + os.sep) in tgt
            if is_patch and not os.path.isfile(tgt):
                continue
            if os.path.isfile(tgt):
                bak = os.path.join(backup_dir, os.path.relpath(tgt, GAME_ROOT))
                ensure_dir(os.path.dirname(bak))
                shutil.copy2(tgt, bak)
            else:
                if is_patch:
                    continue
                ensure_dir(os.path.dirname(tgt))
            shutil.copy2(enc, tgt)
            deployed += 1

    with open(os.path.join(BACKUP_ROOT, "LATEST.txt"), "w", encoding="utf-8") as fp:
        fp.write(backup_dir + "\n")

    # spot
    for rel in ["main.luac", os.path.join("tbx", "npc_data.luac"),
                os.path.join("Config", "WordsConfig.luac")]:
        p = os.path.join(GAME_ROOT, "src", rel)
        with open(p, "rb") as fp:
            sig = fp.read(10)
        print("[spot]", rel, "SIGN_OK" if sig == b"YSZTMB2CP!" else "BAD")

    print("[deploy] copies", deployed)
    print("[backup]", backup_dir)
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
