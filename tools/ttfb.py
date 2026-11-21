"""Time-to-first-byte / total time of the exact git log command gitk-ng runs.

    python tools/ttfb.py [repository [git log arguments...]]
"""
import os
import shutil
import subprocess
import sys
import time

GIT = os.environ.get("GITK_NG_GIT") or shutil.which("git")
repo = sys.argv[1] if len(sys.argv) > 1 else "."
extra = sys.argv[2:]
args = [GIT, "-c", "core.quotepath=false", "-c", "log.showSignature=false", "-c", "color.ui=false",
        "-c", "i18n.logOutputEncoding=UTF-8", "log", "--no-color", "-z",
        "--pretty=format:%m%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%s", "--parents", "--boundary", "--date-order"] + (extra or ["--all"]) + ["--"]
env = dict(os.environ, GIT_OPTIONAL_LOCKS="0")
for _ in range(3):
    t0 = time.perf_counter()
    p = subprocess.Popen(args, cwd=repo, stdout=subprocess.PIPE, stdin=subprocess.DEVNULL, env=env)
    first = p.stdout.read(1)
    t1 = time.perf_counter()
    rest = p.stdout.read()
    p.wait()
    t2 = time.perf_counter()
    print(f"ttfb={1000*(t1-t0):.0f}ms total={1000*(t2-t0):.0f}ms bytes={len(first)+len(rest)}")
