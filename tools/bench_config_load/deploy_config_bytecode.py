#!/usr/bin/env python3
"""Compile tbx/xml/Config/proto(+ProtoLua) to 32-bit Lua bytecode, YSZT-encrypt,
backup and deploy into E:/YZST src + Patch. Does NOT touch other Lua.

Usage (from anywhere):
  python deploy_config_bytecode.py
Env:
  YZST_GAME_ROOT   default E:/YZST
  YZST_LUA_ROOT    default E:/YZST_lua_decrypted
  LUAC32_EXE       default ../../../Lua_5_1_4/src/luac32.exe
"""

from __future__ import print_function

import datetime
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
DECRYPT_PY = os.path.abspath(os.path.join(
    REPO_ROOT, "..", "..", "YZST_lua_decrypted", "decrypt_yszt_lua.py"))
# Prefer sibling of Desktop/lua_debug layout
if not os.path.isfile(DECRYPT_PY):
    DECRYPT_PY = r"E:\YZST_lua_decrypted\decrypt_yszt_lua.py"

GAME_ROOT = os.environ.get("YZST_GAME_ROOT", r"E:\YZST")
LUA_ROOT = os.environ.get("YZST_LUA_ROOT", r"E:\YZST_lua_decrypted")
SRC = os.path.join(LUA_ROOT, "src")
LUAC32 = os.environ.get(
    "LUAC32_EXE",
    os.path.abspath(os.path.join(REPO_ROOT, "..", "Lua_5_1_4", "src", "luac32.exe")))
PLAIN_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_luac32")
ENC_OUT = os.path.join(REPO_ROOT, "build", "generated", "yzst_luac32_enc")
BACKUP_ROOT = os.environ.get(
    "YZST_BC_BACKUP",
    os.path.join(REPO_ROOT, "build", "generated", "yzst_official_bc_backup"))
PYTHON = os.environ.get("PYTHON", r"E:\msys64\mingw64\bin\python.exe")

# Only these categories (relative under src/)
JOBS = [
    ("tbx", "*.lua"),
    ("xml", "*.lua"),
    ("Config", "*.lua"),
    (os.path.join("app", "net", "ProtoMsg"), "*_pb.lua"),
    (os.path.join("app", "net", "ProtoLua"), "*.lua"),
]


def list_files(dir_path, pattern):
    import glob
    return sorted(glob.glob(os.path.join(dir_path, pattern)))


def ensure_dir(path):
    os.makedirs(path, exist_ok=True)


def compile_one(luac, src_lua, out_luac):
    ensure_dir(os.path.dirname(out_luac))
    cmd = [luac, "-s", "-o", out_luac, src_lua]
    r = subprocess.call(cmd)
    if r != 0 or not os.path.isfile(out_luac):
        raise RuntimeError("luac failed rc=%s %s" % (r, cmd))


def main():
    if not os.path.isfile(LUAC32):
        print("[ERROR] luac32.exe not found:", LUAC32, file=sys.stderr)
        return 1
    if not os.path.isfile(DECRYPT_PY):
        print("[ERROR] decrypt_yszt_lua.py not found:", DECRYPT_PY, file=sys.stderr)
        return 1
    if not os.path.isfile(PYTHON):
        print("[ERROR] python not found:", PYTHON, file=sys.stderr)
        return 1
    if not os.path.isdir(SRC):
        print("[ERROR] decrypted src missing:", SRC, file=sys.stderr)
        return 1

    stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    backup_dir = os.path.join(BACKUP_ROOT, stamp)
    ensure_dir(backup_dir)
    ensure_dir(PLAIN_OUT)
    ensure_dir(ENC_OUT)

    print("=== deploy_config_bytecode ===")
    print("GAME_ROOT=", GAME_ROOT)
    print("LUA_ROOT=", LUA_ROOT)
    print("LUAC32=", LUAC32)
    print("BACKUP=", backup_dir)

    # 1) compile
    compiled = []
    for rel_dir, pattern in JOBS:
        in_dir = os.path.join(SRC, rel_dir)
        files = list_files(in_dir, pattern)
        print("[compile]", rel_dir, "files=", len(files))
        for src_lua in files:
            rel = os.path.relpath(src_lua, SRC)
            root, _ = os.path.splitext(rel)
            out_plain = os.path.join(PLAIN_OUT, root + ".luac")
            compile_one(LUAC32, src_lua, out_plain)
            compiled.append(root.replace("\\", "/"))

    print("[compile] done", len(compiled))

    # 2) encrypt tree
    r = subprocess.call([PYTHON, DECRYPT_PY, "--encrypt-tree", PLAIN_OUT, ENC_OUT])
    if r != 0:
        print("[ERROR] encrypt-tree failed", file=sys.stderr)
        return 1

    # 3) backup + deploy
    deployed = 0
    for root in compiled:
        enc_path = os.path.join(ENC_OUT, root.replace("/", os.sep) + ".luac")
        if not os.path.isfile(enc_path):
            print("[WARN] missing enc", enc_path)
            continue
        targets = [
            os.path.join(GAME_ROOT, "src", root.replace("/", os.sep) + ".luac"),
            os.path.join(GAME_ROOT, "config", "Patch", "src",
                         root.replace("/", os.sep) + ".luac"),
        ]
        for tgt in targets:
            # only write Patch if that path already exists (hot-update override)
            if "config" + os.sep + "Patch" in tgt and not os.path.isfile(tgt):
                continue
            if os.path.isfile(tgt):
                bak = os.path.join(backup_dir, os.path.relpath(tgt, GAME_ROOT))
                ensure_dir(os.path.dirname(bak))
                shutil.copy2(tgt, bak)
            else:
                # still allow creating under src/ if missing
                if "config" + os.sep + "Patch" in tgt:
                    continue
                ensure_dir(os.path.dirname(tgt))
            shutil.copy2(enc_path, tgt)
            deployed += 1

    # write manifest
    with open(os.path.join(backup_dir, "MANIFEST.txt"), "w", encoding="utf-8") as fp:
        fp.write("stamp=%s\n" % stamp)
        fp.write("compiled=%d\ndeployed_copies=%d\n" % (len(compiled), deployed))
        for root in compiled:
            fp.write(root + ".luac\n")

    # pointer to latest
    latest = os.path.join(BACKUP_ROOT, "LATEST.txt")
    ensure_dir(BACKUP_ROOT)
    with open(latest, "w", encoding="utf-8") as fp:
        fp.write(backup_dir + "\n")

    print("[deploy] copies written:", deployed)
    print("[backup] ", backup_dir)
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
