#!/usr/bin/env python3
"""Build every firmware target, one at a time.

    python tools/build_all.py                 every non-frozen board in
                                              tools/boards.json, then the companion
                                              helpers (esp32dev, heltec)
    python tools/build_all.py --only cyd,twatch-s3
    python tools/build_all.py --group std     only espressif32 boards (plus companion)
    python tools/build_all.py --group c5      only the pioarduino boards (C5/P4)
    python tools/build_all.py --skip-companion
    python tools/build_all.py --include-frozen   also the old-layout boards
    python tools/build_all.py --keep-going    build the rest after a failure, then report
    python tools/build_all.py --dry-run       print the commands, build nothing

Runs `pio run -e <env>` for each board (and `pio run -d companion -e <env>` for
the companion helpers). The C5/P4 boards run from ~/.pioarduino, their own
PlatformIO core, the same way tools/flash_known.py does. One build at a time:
two pio runs at once can wipe each other's .pio/build folders.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOARDS_FILE = os.path.join(ROOT, "tools", "boards.json")
COMPANION_INI = os.path.join(ROOT, "companion", "platformio.ini")


def load_boards():
    with open(BOARDS_FILE, encoding="utf-8") as f:
        return json.load(f)["boards"]


def companion_envs():
    """env names from companion/platformio.ini, in file order."""
    try:
        text = open(COMPANION_INI, encoding="utf-8", errors="replace").read()
    except OSError:
        return []
    return re.findall(r"^\[env:([^\]]+)\]", text, flags=re.M)


def find_pio():
    p = shutil.which("pio")
    if p:
        return p
    home = os.path.expanduser("~")
    for rel in (("penv", "Scripts", "pio.exe"), ("penv", "bin", "pio"), ("bin", "pio")):
        c = os.path.join(home, ".platformio", *rel)
        if os.path.exists(c):
            return c
    return "pio"


def core_env(core):
    """Environment for a pioarduino build: its own core dir, no MSYSTEM."""
    e = {k: v for k, v in os.environ.items() if k != "MSYSTEM"}
    e["PLATFORMIO_CORE_DIR"] = core
    e["PYTHONIOENCODING"] = "utf-8"
    return e


def task_for(env, tool, companion=False):
    """(label, argv, env or None) for one build."""
    extra = None
    if tool == "pioarduino":
        core = os.path.join(os.path.expanduser("~"), ".pioarduino")
        exe = os.path.join(core, "penv", "Scripts", "pio.exe")
        pio = exe if os.path.exists(exe) else find_pio()
        extra = core_env(core)
    else:
        pio = find_pio()
    if companion:
        cmd = [pio, "run", "-d", "companion", "-e", env]
        label = "companion:" + env
    else:
        cmd = [pio, "run", "-e", env]
        label = env
    return label, cmd, extra


def pick(a, name, default=None):
    if name in a:
        i = a.index(name)
        return a[i + 1] if i + 1 < len(a) else default
    return default


def main(argv):
    args = argv
    only = pick(args, "--only")
    group = pick(args, "--group", "all")
    skip_companion = "--skip-companion" in args
    include_frozen = "--include-frozen" in args
    keep_going = "--keep-going" in args
    dry_run = "--dry-run" in args

    if group not in ("all", "std", "c5"):
        sys.exit("--group must be all, std or c5")

    boards = load_boards()
    want = None
    if only is not None:
        want = set(x.strip() for x in only.split(",") if x.strip())

    tasks = []
    known = set()
    for b in boards:
        env = b["env"]
        known.add(env)
        if b.get("frozen") and not include_frozen and (want is None or env not in want):
            continue
        if group == "std" and b["tool"] != "espressif32":
            continue
        if group == "c5" and b["tool"] != "pioarduino":
            continue
        if want is not None and env not in want:
            continue
        tasks.append(task_for(env, b["tool"]))

    if not skip_companion and group != "c5":
        for env in companion_envs():
            known.add(env)
            if want is not None and env not in want:
                continue
            tasks.append(task_for(env, "espressif32", companion=True))

    if want is not None:
        unknown = sorted(want - known)
        if unknown:
            sys.exit("unknown board: %s\n(see: python tools/boards.py list --status all)"
                     % ", ".join(unknown))

    if not tasks:
        sys.exit("nothing to build")

    print("Building %d target(s)%s." % (len(tasks), " (dry run)" if dry_run else ""))
    results = []
    t0 = time.time()
    for label, cmd, env in tasks:
        print("\n==> %s" % label, flush=True)
        print("    " + " ".join('"%s"' % c if " " in c else c for c in cmd), flush=True)
        if dry_run:
            results.append((label, None))
            continue
        r = subprocess.run(cmd, cwd=ROOT, env=env)
        ok = r.returncode == 0
        results.append((label, ok))
        if not ok and not keep_going:
            break

    built = [l for l, ok in results if ok]
    failed = [l for l, ok in results if ok is False]
    ran = [l for l, ok in results if ok is not None]

    print("\n" + "=" * 64)
    print("Summary: %d built, %d failed, %d not built, %.1f min"
          % (len(built), len(failed), len(tasks) - len(ran), (time.time() - t0) / 60.0))
    if built:
        print("Built: " + " ".join(built))
    if failed:
        print("FAILED: " + " ".join(failed))
    if dry_run:
        print("Dry run: %d command(s) printed, nothing built." % len(tasks))
        return 0
    if len(ran) < len(tasks):
        print("Not built (stopped at first failure): " + " ".join(l for l, _, _ in tasks[len(ran):]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
