#!/usr/bin/env python3
"""Compile full decrypted YZST src to LuaJIT bytecode, YSZT-encrypt,
backup and deploy into E:/YZST/src (and Patch override if present).

Usage:
  python deploy_lj_bytecode.py
Env:
  YZST_GAME_ROOT, YZST_LUA_ROOT, LJ_EXE, PYTHON
"""

from __future__ import print_function

import datetime
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
DECRYPT_PY = r"E:\YSZT_lua_decrypted\decrypt_yszt_lua.py"

GAME_ROOT = os.environ.get("YZST_GAME_ROOT", r"E:\YZST")
LUA_ROOT = os.environ.get("YZST_LUA_ROOT", r"E:\YSZT_lua_decrypted")
LJ_EXE = os.environ.get(
    "LJ_EXE",
    os.path.abspath(os.path.join(REPO_ROOT, "..", "LuaJIT", "src", "luajit.exe")))
LJ_DIR = os.path.dirname(LJ_EXE)
PLAIN_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_ljbc_full")
ENC_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_ljbc_full_enc")
BACKUP_ROOT = os.environ.get(
    "YZST_LJBC_BACKUP",
    os.path.join(REPO_ROOT, "build", "generated", "yzst_ljbc_deploy_backup"))
PYTHON = os.environ.get("PYTHON", r"E:\msys64\mingw64\bin\python.exe")
COMPILE_LUA = os.path.join(SCRIPT_DIR, "compile_lj_bytecode_full.lua")
SKIP_COMPILE = os.environ.get("SKIP_COMPILE", "") == "1"


def ensure_dir(path):
    os.makedirs(path, exist_ok=True)


def is_lj_bc(path):
    with open(path, "rb") as fp:
        mag = fp.read(3)
    return mag == b"\x1bLJ"


def main():
    if not os.path.isfile(LJ_EXE):
        print("[ERROR] luajit.exe missing:", LJ_EXE, file=sys.stderr)
        return 1
    if not os.path.isfile(DECRYPT_PY):
        print("[ERROR] decrypt_yszt_lua.py missing:", DECRYPT_PY, file=sys.stderr)
        return 1
    if not os.path.isfile(PYTHON):
        print("[ERROR] python missing:", PYTHON, file=sys.stderr)
        return 1

    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    backup_dir = os.path.join(BACKUP_ROOT, stamp)
    ensure_dir(backup_dir)
    ensure_dir(PLAIN_OUT)
    ensure_dir(ENC_OUT)

    print("=== deploy_lj_bytecode ===")
    print("GAME_ROOT=", GAME_ROOT)
    print("LUA_ROOT=", LUA_ROOT)
    print("LJ_EXE=", LJ_EXE)
    print("PLAIN_OUT=", PLAIN_OUT)
    print("ENC_OUT=", ENC_OUT)
    print("BACKUP=", backup_dir)

    # 0) ensure game liblua.dll is the LuaJIT build
    src_dll = os.path.join(LJ_DIR, "liblua.dll")
    dst_dll = os.path.join(GAME_ROOT, "liblua.dll")
    if os.path.isfile(src_dll) and os.path.isfile(dst_dll):
        if os.path.getsize(src_dll) != os.path.getsize(dst_dll) or (
                os.path.getmtime(src_dll) > os.path.getmtime(dst_dll) + 1):
            bak_dll = os.path.join(backup_dir, "liblua.dll.before_lj_deploy")
            shutil.copy2(dst_dll, bak_dll)
            shutil.copy2(src_dll, dst_dll)
            print("[dll] installed LuaJIT liblua.dll ->", dst_dll)
        else:
            print("[dll] game liblua.dll already matches LuaJIT build size/mtime-ish")
    else:
        print("[WARN] skip dll sync; src=%s dst=%s" % (src_dll, dst_dll))

    # 1) compile full tree with LuaJIT
    if not SKIP_COMPILE:
        env = os.environ.copy()
        env["YZST_LUA_ROOT"] = LUA_ROOT
        env["LJBC_OUT"] = PLAIN_OUT
        print("[compile] starting full LJ bytecode ...")
        r = subprocess.call([LJ_EXE, COMPILE_LUA], cwd=LJ_DIR, env=env)
        if r != 0:
            print("[ERROR] compile failed rc=%s" % r, file=sys.stderr)
            return 1
    else:
        print("[compile] SKIP_COMPILE=1")

    # sanity: count + magic
    plain_files = []
    for root, _dirs, files in os.walk(PLAIN_OUT):
        for name in files:
            if name.lower().endswith(".luac"):
                plain_files.append(os.path.join(root, name))
    if not plain_files:
        print("[ERROR] no plain LJ bytecode under", PLAIN_OUT, file=sys.stderr)
        return 1
    bad_magic = 0
    for p in plain_files[:20]:
        if not is_lj_bc(p):
            bad_magic += 1
            print("[ERROR] not LJ magic:", p, file=sys.stderr)
    if bad_magic:
        return 1
    print("[compile] plain luac count=", len(plain_files))

    # 2) encrypt
    if os.path.isdir(ENC_OUT):
        shutil.rmtree(ENC_OUT)
    ensure_dir(ENC_OUT)
    r = subprocess.call([PYTHON, DECRYPT_PY, "--encrypt-tree", PLAIN_OUT, ENC_OUT])
    if r != 0:
        print("[ERROR] encrypt-tree failed", file=sys.stderr)
        return 1

    # 3) backup + deploy
    deployed = 0
    missing_game = 0
    manifest = []
    for plain in plain_files:
        rel = os.path.relpath(plain, PLAIN_OUT)
        enc_path = os.path.join(ENC_OUT, rel)
        if not os.path.isfile(enc_path):
            print("[WARN] missing enc", enc_path)
            continue
        # verify SIGN
        with open(enc_path, "rb") as fp:
            if fp.read(10) != b"YSZTMB2CP!":
                print("[ERROR] bad SIGN", enc_path, file=sys.stderr)
                return 1

        targets = [
            os.path.join(GAME_ROOT, "src", rel),
            os.path.join(GAME_ROOT, "config", "Patch", "src", rel),
        ]
        wrote_any = False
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
                # create under src/
                ensure_dir(os.path.dirname(tgt))
                missing_game += 1
            shutil.copy2(enc_path, tgt)
            deployed += 1
            wrote_any = True
        if wrote_any:
            manifest.append(rel.replace("\\", "/"))

    with open(os.path.join(backup_dir, "MANIFEST.txt"), "w", encoding="utf-8") as fp:
        fp.write("stamp=%s\n" % stamp)
        fp.write("plain=%d\ndeployed_copies=%d\nnew_src_paths=%d\n" % (
            len(plain_files), deployed, missing_game))
        for rel in manifest:
            fp.write(rel + "\n")

    latest = os.path.join(BACKUP_ROOT, "LATEST.txt")
    ensure_dir(BACKUP_ROOT)
    with open(latest, "w", encoding="utf-8") as fp:
        fp.write(backup_dir + "\n")

    # spot-check a few deployed files have SIGN
    spot = [
        os.path.join(GAME_ROOT, "src", "main.luac"),
        os.path.join(GAME_ROOT, "src", "tbx", "npc_data.luac"),
        os.path.join(GAME_ROOT, "src", "Config", "WordsConfig.luac"),
    ]
    for p in spot:
        if not os.path.isfile(p):
            print("[spot] missing", p)
            continue
        with open(p, "rb") as fp:
            sig = fp.read(10)
        print("[spot]", p, "SIGN_OK" if sig == b"YSZTMB2CP!" else ("BAD:" + repr(sig)))

    print("[deploy] copies written:", deployed)
    print("[deploy] new src paths created:", missing_game)
    print("[backup]", backup_dir)
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
