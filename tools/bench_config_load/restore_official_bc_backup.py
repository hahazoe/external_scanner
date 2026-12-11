#!/usr/bin/env python3
"""Restore E:/YZST files from a deploy_config_bytecode backup."""

import os
import shutil
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
BACKUP_ROOT = os.path.join(REPO_ROOT, "build", "generated", "yzst_official_bc_backup")
GAME_ROOT = os.environ.get("YZST_GAME_ROOT", r"E:\YZST")


def main():
    if len(sys.argv) > 1:
        backup_dir = sys.argv[1]
    else:
        latest = os.path.join(BACKUP_ROOT, "LATEST.txt")
        if not os.path.isfile(latest):
            print("[ERROR] no LATEST.txt at", latest, file=sys.stderr)
            return 1
        with open(latest, "r", encoding="utf-8") as fp:
            backup_dir = fp.read().strip()
    if not os.path.isdir(backup_dir):
        print("[ERROR] backup missing:", backup_dir, file=sys.stderr)
        return 1

    print("Restoring from:", backup_dir)
    print("Game root:", GAME_ROOT)
    n = 0
    for r, _, fs in os.walk(backup_dir):
        for f in fs:
            if f == "MANIFEST.txt":
                continue
            src = os.path.join(r, f)
            rel = os.path.relpath(src, backup_dir)
            dst = os.path.join(GAME_ROOT, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
            n += 1
            print("restored", rel.replace("\\", "/"))
    print("files", n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
