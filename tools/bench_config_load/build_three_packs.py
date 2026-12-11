#!/usr/bin/env python3
"""Build three encrypted Lua packs in parallel from YZST decrypted src.

  1) plain_enc/  — encrypt plain .lua as-is
  2) lnum_enc/   — luac32 (double+int64) then encrypt
  3) lj_enc/     — LuaJIT string.dump bytecode then encrypt

Heavy work (compile + encrypt) shares one ProcessPool sized to CPU count so
all three pipelines run concurrently without 3x oversubscribe.

Usage:
  python build_three_packs.py [--jobs N] [--out DIR]
Env:
  YZST_LUA_ROOT, YZST_TRIPLE_OUT, LUAC32_EXE, LJ_EXE, PYTHON
"""
from __future__ import print_function

import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor, as_completed

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
DECRYPT_PY = r"E:\YZST_lua_decrypted\decrypt_yszt_lua.py"
DEFAULT_LUA_ROOT = os.environ.get("YZST_LUA_ROOT", r"E:\YZST_lua_decrypted")
DEFAULT_OUT = os.environ.get(
    "YZST_TRIPLE_OUT",
    os.path.join(REPO_ROOT, "build", "generated", "yzst_triple"),
)
DEFAULT_LUAC32 = os.environ.get(
    "LUAC32_EXE",
    os.path.abspath(os.path.join(REPO_ROOT, "..", "Lua_5_1_4", "src", "luac32.exe")),
)
DEFAULT_LJ = os.environ.get(
    "LJ_EXE",
    os.path.abspath(os.path.join(REPO_ROOT, "..", "LuaJIT", "src", "luajit.exe")),
)
LJ_ONE_LUA = os.path.join(SCRIPT_DIR, "compile_lj_one.lua")

SIGN = b"YSZTMB2CP!"

# Set by pool initializer in worker processes.
_encrypt_mod = None


def default_jobs():
    return max(1, os.cpu_count() or 4)


def log(pipe, msg):
    print("[%s] %s" % (pipe, msg), flush=True)


def ensure_dir(path):
    os.makedirs(path, exist_ok=True)


def list_lua(src_root):
    out = []
    for root, _dirs, files in os.walk(src_root):
        for name in files:
            if name.lower().endswith(".lua"):
                full = os.path.join(root, name)
                rel = os.path.relpath(full, src_root)
                out.append((full, rel.replace("\\", "/")))
    out.sort(key=lambda x: x[1].lower())
    return out


def rel_to_luac(rel_lua):
    root, _ext = os.path.splitext(rel_lua)
    return root + ".luac"


def load_encrypt_module(decrypt_py):
    spec = importlib.util.spec_from_file_location("yzst_decrypt_encrypt", decrypt_py)
    if spec is None or spec.loader is None:
        raise RuntimeError("cannot load %s" % decrypt_py)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def pool_initializer(decrypt_py):
    global _encrypt_mod
    _encrypt_mod = load_encrypt_module(decrypt_py)


def work_encrypt(item):
    """Encrypt one plain file -> dst. item=(src, dst)."""
    src, dst = item
    try:
        ensure_dir(os.path.dirname(os.path.abspath(dst)) or ".")
        _encrypt_mod.encrypt_file(src, dst)
        with open(dst, "rb") as fp:
            head = fp.read(10)
        if head != SIGN:
            return "fail", src, "bad SIGN after encrypt"
        return "ok", src, None
    except Exception as exc:
        return "fail", src, str(exc)


def work_luac32(item):
    """Compile one file with luac32. item=(luac32, src, dst)."""
    luac32, src, dst = item
    try:
        ensure_dir(os.path.dirname(os.path.abspath(dst)) or ".")
        proc = subprocess.Popen(
            [luac32, "-s", "-o", dst, src],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        _out, err = proc.communicate()
        if proc.returncode != 0 or not os.path.isfile(dst):
            msg = (err or b"").decode("utf-8", "replace").strip() or (
                "luac32 rc=%s" % proc.returncode
            )
            return "fail", src, msg
        with open(dst, "rb") as fp:
            mag = fp.read(12)
        if mag[:4] != b"\x1bLua" or mag[10:12] != b"\x08\x08":
            return "fail", src, "bad LNUM magic %s" % mag.hex()
        return "ok", src, None
    except Exception as exc:
        return "fail", src, str(exc)


def work_luajit(item):
    """Compile one file via luajit + compile_lj_one.lua (string.dump).

    item=(luajit, helper_lua, src, dst). Uses string.dump instead of -b
    because this tree's luajit.exe has no jit.bcsave modules installed.
    """
    luajit, helper_lua, src, dst = item
    try:
        ensure_dir(os.path.dirname(os.path.abspath(dst)) or ".")
        proc = subprocess.Popen(
            [luajit, helper_lua, src, dst],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        _out, err = proc.communicate()
        if proc.returncode != 0 or not os.path.isfile(dst):
            msg = (err or b"").decode("utf-8", "replace").strip() or (
                "luajit rc=%s" % proc.returncode
            )
            return "fail", src, msg
        with open(dst, "rb") as fp:
            mag = fp.read(3)
        if mag != b"\x1bLJ":
            return "fail", src, "bad LJ magic %s" % mag.hex()
        return "ok", src, None
    except Exception as exc:
        return "fail", src, str(exc)


def run_jobs(pool, label, pipe, work_fn, items, fail_limit=30):
    """Submit items to shared pool; return (ok, fail, fails_list)."""
    if not items:
        return 0, 0, []
    t0 = time.time()
    ok = fail = 0
    fails = []
    futs = {pool.submit(work_fn, item): item for item in items}
    done = 0
    total = len(futs)
    for fut in as_completed(futs):
        done += 1
        kind, src, err = fut.result()
        if kind == "ok":
            ok += 1
        else:
            fail += 1
            fails.append((src, err))
            if fail <= fail_limit:
                log(pipe, "FAIL %s: %s" % (src, err))
        if done % 200 == 0 or done == total:
            log(
                pipe,
                "%s %d/%d ok=%d fail=%d (%.1fs)"
                % (label, done, total, ok, fail, time.time() - t0),
            )
    log(
        pipe,
        "%s done ok=%d fail=%d in %.1fs"
        % (label, ok, fail, time.time() - t0),
    )
    return ok, fail, fails


def prepare_outdir(path):
    if os.path.isdir(path):
        shutil.rmtree(path)
    ensure_dir(path)


def pipeline_plain(pool, files, out_dir):
    pipe = "plain"
    t0 = time.time()
    log(pipe, "start encrypt-only -> %s (%d files)" % (out_dir, len(files)))
    prepare_outdir(out_dir)
    items = []
    for src, rel in files:
        dst = os.path.join(out_dir, rel_to_luac(rel).replace("/", os.sep))
        items.append((src, dst))
    ok, fail, fails = run_jobs(pool, "encrypt", pipe, work_encrypt, items)
    log(pipe, "finished in %.1fs" % (time.time() - t0))
    return {"pipe": pipe, "ok": ok, "fail": fail, "fails": fails, "out": out_dir}


def pipeline_lnum(pool, files, work_plain, out_dir, luac32):
    pipe = "lnum"
    t0 = time.time()
    log(pipe, "start luac32+encrypt -> %s (%d files)" % (out_dir, len(files)))
    prepare_outdir(work_plain)
    prepare_outdir(out_dir)
    compile_items = []
    for src, rel in files:
        dst = os.path.join(work_plain, rel_to_luac(rel).replace("/", os.sep))
        compile_items.append((luac32, src, dst))
    ok_c, fail_c, fails_c = run_jobs(
        pool, "compile", pipe, work_luac32, compile_items
    )
    enc_items = []
    for _luac32, src, plain_dst in compile_items:
        if not os.path.isfile(plain_dst):
            continue
        rel = os.path.relpath(plain_dst, work_plain)
        enc_dst = os.path.join(out_dir, rel)
        enc_items.append((plain_dst, enc_dst))
    ok_e, fail_e, fails_e = run_jobs(pool, "encrypt", pipe, work_encrypt, enc_items)
    log(pipe, "finished in %.1fs" % (time.time() - t0))
    return {
        "pipe": pipe,
        "ok": ok_e,
        "fail": fail_c + fail_e,
        "fails": fails_c + fails_e,
        "out": out_dir,
        "compile_ok": ok_c,
        "compile_fail": fail_c,
    }


def pipeline_lj(pool, files, work_plain, out_dir, luajit, helper_lua):
    pipe = "lj"
    t0 = time.time()
    log(pipe, "start luajit+encrypt -> %s (%d files)" % (out_dir, len(files)))
    prepare_outdir(work_plain)
    prepare_outdir(out_dir)
    compile_items = []
    for src, rel in files:
        dst = os.path.join(work_plain, rel_to_luac(rel).replace("/", os.sep))
        compile_items.append((luajit, helper_lua, src, dst))
    ok_c, fail_c, fails_c = run_jobs(
        pool, "compile", pipe, work_luajit, compile_items
    )
    enc_items = []
    for _lj, _helper, src, plain_dst in compile_items:
        if not os.path.isfile(plain_dst):
            continue
        rel = os.path.relpath(plain_dst, work_plain)
        enc_dst = os.path.join(out_dir, rel)
        enc_items.append((plain_dst, enc_dst))
    ok_e, fail_e, fails_e = run_jobs(pool, "encrypt", pipe, work_encrypt, enc_items)
    log(pipe, "finished in %.1fs" % (time.time() - t0))
    return {
        "pipe": pipe,
        "ok": ok_e,
        "fail": fail_c + fail_e,
        "fails": fails_c + fails_e,
        "out": out_dir,
        "compile_ok": ok_c,
        "compile_fail": fail_c,
    }


def spot_check(out_dir, decrypt_mod, expect):
    """expect: 'plain' | 'lnum' | 'lj'"""
    samples = []
    for root, _dirs, files in os.walk(out_dir):
        for name in files:
            if name.lower().endswith(".luac"):
                samples.append(os.path.join(root, name))
                if len(samples) >= 5:
                    break
        if len(samples) >= 5:
            break
    results = []
    for path in samples:
        with open(path, "rb") as fp:
            data = fp.read()
        if not data.startswith(SIGN):
            results.append((path, "NO_SIGN"))
            continue
        plain = decrypt_mod.xxtea_decrypt(data[len(SIGN) :], decrypt_mod.KEY)
        if plain is None:
            results.append((path, "DECRYPT_FAIL"))
            continue
        if expect == "lj":
            ok = plain[:3] == b"\x1bLJ"
            results.append((path, "LJ_OK" if ok else "LJ_BAD:" + plain[:8].hex()))
        elif expect == "lnum":
            ok = plain[:4] == b"\x1bLua" and plain[10:12] == b"\x08\x08"
            results.append((path, "LNUM_OK" if ok else "LNUM_BAD:" + plain[:12].hex()))
        else:
            # plain source: not bytecode magic
            is_bc = plain[:4] == b"\x1bLua" or plain[:3] == b"\x1bLJ"
            results.append((path, "PLAIN_OK" if not is_bc else "PLAIN_LOOKS_BC"))
    return results


def count_luac(root):
    n = 0
    for _r, _d, files in os.walk(root):
        for name in files:
            if name.lower().endswith(".luac"):
                n += 1
    return n


def main():
    ap = argparse.ArgumentParser(description="Build three encrypted Lua packs in parallel")
    ap.add_argument("--jobs", type=int, default=0, help="global heavy-worker cap (default: CPU)")
    ap.add_argument("--out", default=DEFAULT_OUT, help="output root directory")
    ap.add_argument("--lua-root", default=DEFAULT_LUA_ROOT, help="decrypted client root")
    ap.add_argument("--luac32", default=DEFAULT_LUAC32, help="path to luac32.exe")
    ap.add_argument("--luajit", default=DEFAULT_LJ, help="path to luajit.exe")
    ap.add_argument("--decrypt-py", default=DECRYPT_PY, help="decrypt_yszt_lua.py path")
    args = ap.parse_args()

    jobs = args.jobs if args.jobs > 0 else default_jobs()
    lua_root = args.lua_root
    src_root = os.path.join(lua_root, "src")
    out_root = args.out
    work_root = os.path.join(out_root, "_work")

    for path, label in (
        (src_root, "src"),
        (args.luac32, "luac32"),
        (args.luajit, "luajit"),
        (args.decrypt_py, "decrypt_py"),
        (LJ_ONE_LUA, "compile_lj_one.lua"),
    ):
        if not os.path.exists(path):
            print("[ERROR] missing %s: %s" % (label, path), file=sys.stderr)
            return 1

    files = list_lua(src_root)
    if not files:
        print("[ERROR] no .lua under", src_root, file=sys.stderr)
        return 1

    ensure_dir(out_root)
    plain_enc = os.path.join(out_root, "plain_enc")
    lnum_enc = os.path.join(out_root, "lnum_enc")
    lj_enc = os.path.join(out_root, "lj_enc")
    lnum_plain = os.path.join(work_root, "lnum_plain")
    lj_plain = os.path.join(work_root, "lj_plain")

    print("=== build_three_packs ===", flush=True)
    print("src=%s (%d lua)" % (src_root, len(files)), flush=True)
    print("out=%s" % out_root, flush=True)
    print("jobs=%d (global heavy workers)" % jobs, flush=True)
    print("luac32=%s" % args.luac32, flush=True)
    print("luajit=%s" % args.luajit, flush=True)

    t0 = time.time()
    results = {}
    with ProcessPoolExecutor(
        max_workers=jobs,
        initializer=pool_initializer,
        initargs=(args.decrypt_py,),
    ) as pool:
        with ThreadPoolExecutor(max_workers=3) as pipes:
            f_plain = pipes.submit(pipeline_plain, pool, files, plain_enc)
            f_lnum = pipes.submit(
                pipeline_lnum, pool, files, lnum_plain, lnum_enc, args.luac32
            )
            f_lj = pipes.submit(
                pipeline_lj, pool, files, lj_plain, lj_enc, args.luajit, LJ_ONE_LUA
            )
            for fut in as_completed([f_plain, f_lnum, f_lj]):
                res = fut.result()
                results[res["pipe"]] = res

    decrypt_mod = load_encrypt_module(args.decrypt_py)
    print("", flush=True)
    print("=== summary (%.1fs) ===" % (time.time() - t0), flush=True)
    total_fail = 0
    for name, expect, out_dir in (
        ("plain", "plain", plain_enc),
        ("lnum", "lnum", lnum_enc),
        ("lj", "lj", lj_enc),
    ):
        res = results[name]
        n = count_luac(out_dir)
        total_fail += res["fail"]
        print(
            "[%s] ok=%d fail=%d luac=%d/%d out=%s"
            % (name, res["ok"], res["fail"], n, len(files), out_dir),
            flush=True,
        )
        for path, tag in spot_check(out_dir, decrypt_mod, expect):
            print("  spot %s %s" % (tag, path), flush=True)
        if res["fails"]:
            print("  first fails:", flush=True)
            for src, err in res["fails"][:10]:
                print("    %s :: %s" % (src, err), flush=True)

    print("done", flush=True)
    return 1 if total_fail else 0


if __name__ == "__main__":
    # Windows process pool requires guarded main.
    sys.exit(main())
