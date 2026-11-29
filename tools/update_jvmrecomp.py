#!/usr/bin/env python3
"""update_jvmrecomp.py -- refresh the vendored jvmrecomp in third_party/jvmrecomp.

    python tools/update_jvmrecomp.py <jvmrecomp checkout> [--ref REF] [--worktree]

Copies jvmrecomp's tools/, runtime/ and LICENSE at REF (default HEAD) and
records the commit in third_party/jvmrecomp/PIN. --worktree copies the
checkout's working tree instead (uncommitted changes too, for testing a
jvmrecomp change against the six games; PIN then says "worktree").

ponytail: files deleted upstream linger here; remove them by hand when a
pin bump drops one (git status shows them as unchanged, the diff of PIN's
commits lists them).
"""
import argparse
import io
import os
import shutil
import subprocess
import sys
import tarfile

PARTS = ("tools", "runtime", "LICENSE")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("checkout")
    ap.add_argument("--ref", default="HEAD")
    ap.add_argument("--worktree", action="store_true")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    dest = os.path.join(root, "third_party", "jvmrecomp")
    os.makedirs(dest, exist_ok=True)
    git = ["git", "-C", a.checkout]
    if a.worktree:
        for p in PARTS:
            src = os.path.join(a.checkout, p)
            if os.path.isdir(src):
                shutil.copytree(src, os.path.join(dest, p), dirs_exist_ok=True,
                                ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
            else:
                shutil.copy2(src, os.path.join(dest, p))
        pin = "worktree of " + subprocess.check_output(git + ["rev-parse", "HEAD"], text=True).strip()
    else:
        data = subprocess.check_output(git + ["archive", "--format=tar", a.ref] + list(PARTS))
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            t.extractall(dest, filter="data")
        pin = subprocess.check_output(git + ["rev-parse", a.ref], text=True).strip()
    with open(os.path.join(dest, "PIN"), "w", newline="\n") as f:
        f.write("jvmrecomp %s\n"
                "Vendored with tools/update_jvmrecomp.py; edit jvmrecomp, not this copy.\n" % pin)
    print("third_party/jvmrecomp <- %s" % pin)
    return 0


if __name__ == "__main__":
    sys.exit(main())
