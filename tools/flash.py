#!/usr/bin/env python3
"""SquachWatch-CYD command line flasher for Windows, Linux and macOS.

Flashes the build from this repo (.pio/build/<board>/) over USB by default.
The saved settings in NVS are kept. Needs Python 3.8+ and esptool.

    python tools/flash.py                      asks for board and port; uses the
                                               local build in .pio/build/<board>/
    python tools/flash.py -b cyd-ili9341 -p COM5
    python tools/flash.py --web                asks for board, version and port
    python tools/flash.py --web -b cyd -v latest   newest release on the site
    python tools/flash.py --web -b cyd -v v1.55.0  roll back to an older release
    python tools/flash.py --list-boards
    python tools/flash.py --list-ports

Build the board first, for example:  pio run -e cyd-ili9341
Press Ctrl+C to stop. Nothing is written to the board until the final
"Flashing ..." line. If the local build is not there yet, the script asks
whether to build it first.
"""

import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
from pathlib import Path

DEFAULT_SITE = "https://squachwatch.com/"
DEFAULT_REPO = "skizzophrenic/SquachWatch-CYD"
USER_AGENT = "SquachWatch-CLI-Flasher/1.0"

# Board name (the manifest name and PlatformIO env) -> text for the picker.
BOARDS = [
    ("cyd", '2.8" CYD - ST7789 screen (the usual one)'),
    ("cyd-fast", '2.8" CYD - ST7789 screen at 80 MHz'),
    ("cyd-ili9341", '2.8" CYD - ILI9341 screen (older batch)'),
    ("cyd-ili9341-fast", '2.8" CYD - ILI9341 screen at 80 MHz'),
    ("freenove32", '3.2" resistive - Freenove FNK0103'),
    ("cyd32c", '3.2" capacitive - ESP32-2432S032C'),
    ("cyd35-fast", '3.5" resistive - ESP32-3248S035R (BETA)'),
    ("cyd35c-fast", '3.5" capacitive - ESP32-3248S035C (BETA)'),
    ("awok", 'AWOK 2.4" - ESP32 Marauder v6.1'),
    ("rlphantom-r", 'RL Phantom 2.4" - resistive'),
    ("freenove-s3", 'Freenove ESP32-S3 2.8" - 80 MHz (BETA)'),
    ("freenove-s3-40mhz", 'Freenove ESP32-S3 2.8" - 40 MHz (BETA)'),
    ("freenove-s3-35", 'Freenove ESP32-S3 3.5" (BETA)'),
    ("crowpanel7", 'Elecrow CrowPanel 7" (BETA)'),
    ("tdeck-plus", 'LilyGo T-Deck Plus (BETA)'),
    ("meowkit", 'MeowKit-S3 - the Kickstarter MeowKit (BETA)'),
    ("wio-tracker-l2-pro", 'Seeed Studio Wio Tracker L2 Pro (BETA)'),
    ("nm-cyd-c5", 'RockBase NM-CYD-C5 2.8" - ESP32-C5 (BETA)'),
    ("marauder-v8", 'Marauder V8 - ESP32-C5 (BETA)'),
    ("sticks3", 'M5Stack StickS3 (BETA)'),
    ("cardputer-adv", 'M5Stack Cardputer ADV (BETA)'),
    ("twatch-s3", 'LilyGo T-Watch S3 / S3 Plus (BETA)'),
    ("tab5", 'M5Stack Tab5 - ESP32-P4 (BETA)'),
]
BOARD_LABELS = dict(BOARDS)

ESPTOOL_NEEDS_V5 = ("ESP32-C5", "ESP32-C6", "ESP32-H2", "ESP32-P4")

# Boards whose bootloader starts at 0x0 (ESP32-S3) or 0x2000 (ESP32-C5/P4).
# Every other board in BOARDS is a classic ESP32 with the bootloader at 0x1000.
BOOT_AT_ZERO = {
    "twatch-s3", "sticks3", "cardputer-adv", "freenove-s3", "freenove-s3-40mhz",
    "freenove-s3-35", "tdeck-plus", "meowkit", "wio-tracker-l2-pro", "crowpanel7",
}
BOOT_AT_2000 = {"nm-cyd-c5", "marauder-v8", "tab5"}
NEEDS_V5 = {"nm-cyd-c5", "marauder-v8", "tab5"}


# ---- small helpers ----------------------------------------------------------

def die(msg, code=1):
    print("\nError: " + msg, file=sys.stderr)
    sys.exit(code)


def norm_site(site):
    return site if site.endswith("/") else site + "/"


def kb(n):
    if n >= 1024 * 1024:
        return "%.1f MB" % (n / (1024.0 * 1024.0))
    return "%.1f KB" % (n / 1024.0)


def run_cmd(cmd, timeout=20):
    """Run a command quietly. Returns the CompletedProcess, or None."""
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired):
        return None


def ask_yes_no(prompt, default=False):
    hint = " [Y/n]" if default else " [y/N]"
    try:
        s = input("%s%s: " % (prompt, hint)).strip().lower()
    except (EOFError, KeyboardInterrupt):
        print()
        return default
    if not s:
        return default
    return s in ("y", "yes")


def ask_choice(prompt, count, default=None):
    while True:
        hint = " [1-%d%s]" % (count, ", Enter = %d" % (default + 1) if default is not None else "")
        try:
            s = input("%s%s: " % (prompt, hint)).strip()
        except (EOFError, KeyboardInterrupt):
            print()
            if default is not None:
                return default
            die("No input.")
        if not s and default is not None:
            return default
        if s.isdigit() and 1 <= int(s) <= count:
            return int(s) - 1
        print("  Enter a number from 1 to %d." % count)


# ---- network ----------------------------------------------------------------

def http_open(url, timeout=30):
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    return urllib.request.urlopen(req, timeout=timeout)


def http_get(url, timeout=30):
    with http_open(url, timeout) as r:
        return r.read()


def http_json(url, timeout=30):
    return json.loads(http_get(url, timeout).decode("utf-8", "replace"))


def http_download(url, dest, timeout=60):
    total = 0
    with http_open(url, timeout) as r, open(dest, "wb") as f:
        while True:
            chunk = r.read(65536)
            if not chunk:
                break
            f.write(chunk)
            total += len(chunk)
    return total


# ---- esptool lookup ---------------------------------------------------------

def find_esptool():
    """Find a Python with esptool (or an esptool program on PATH)."""
    py_cands = []
    env = os.environ.get("ESPTOOL_PYTHON")
    if env:
        py_cands.append(env)
    py_cands.append(sys.executable)
    for name in ("python3", "python"):
        w = shutil.which(name)
        if w:
            py_cands.append(w)
    home = Path.home()
    for p in (
        home / ".platformio" / "penv" / "Scripts" / "python.exe",
        home / ".platformio" / "penv" / "bin" / "python",
        home / ".pioarduino" / "penv" / "Scripts" / "python.exe",
        home / ".pioarduino" / "penv" / "bin" / "python",
    ):
        if p.exists():
            py_cands.append(str(p))

    seen = set()
    probe_code = "import esptool, serial, serial.tools.list_ports; print(esptool.__version__)"
    for py in py_cands:
        key = str(Path(py)).lower()
        if key in seen:
            continue
        seen.add(key)
        r = run_cmd([py, "-c", probe_code], 25)
        if r and r.returncode == 0 and r.stdout.strip():
            ver = r.stdout.strip().splitlines()[-1].strip()
            try:
                major = int(ver.split(".")[0])
            except ValueError:
                major = 4
            return {"cmd": [py, "-m", "esptool"], "python": py, "major": major}

    for name in ("esptool", "esptool.exe", "esptool.py"):
        w = shutil.which(name)
        if not w:
            continue
        cmd = [w] if not w.lower().endswith(".py") else [sys.executable, w]
        r = run_cmd(cmd + ["version"], 25)
        if r and r.returncode == 0:
            m = re.search(r"v?(\d+)\.\d+", (r.stdout or "") + (r.stderr or ""))
            major = int(m.group(1)) if m else 5
            return {"cmd": cmd, "python": None, "major": major}
    return None


def esptool_sub(esp, old, new):
    return new if esp["major"] >= 5 else old


# ---- serial ports -----------------------------------------------------------

def native_ports():
    """List serial ports without pyserial (used only as a fallback)."""
    ports = []
    if os.name == "nt":
        try:
            import winreg
            key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM")
            i = 0
            while True:
                try:
                    name, val, _ = winreg.EnumValue(key, i)
                except OSError:
                    break
                if isinstance(val, str) and val.upper().startswith("COM"):
                    ports.append({"device": val, "desc": name, "hwid": "USB"})
                i += 1
        except OSError:
            pass
    else:
        patterns = (
            ["/dev/ttyUSB*", "/dev/ttyACM*", "/dev/cu.usb*", "/dev/cu.usbserial*", "/dev/cu.wchusbserial*", "/dev/cu.SLAB*"]
            if sys.platform == "darwin"
            else ["/dev/ttyUSB*", "/dev/ttyACM*", "/dev/serial/by-id/*"]
        )
        for pat in patterns:
            for dev in sorted(glob.glob(pat)):
                real = os.path.realpath(dev) if "/by-id/" in dev else dev
                if real not in [p["device"] for p in ports]:
                    ports.append({"device": real, "desc": os.path.basename(dev), "hwid": "USB"})
    return ports


def list_ports(esp):
    if esp.get("python"):
        code = (
            "import serial.tools.list_ports as p\n"
            "for c in p.comports():\n"
            "    print('%s|%s|%s' % (c.device, c.description or '', c.hwid or ''))"
        )
        r = run_cmd([esp["python"], "-c", code], 25)
        if r and r.returncode == 0:
            ports = []
            for line in r.stdout.splitlines():
                parts = line.split("|")
                if len(parts) >= 3 and parts[0]:
                    ports.append({"device": parts[0], "desc": parts[1], "hwid": parts[2]})
            if ports:
                return ports
    return native_ports()


def is_usb_port(p):
    h = (p.get("hwid") or "").upper()
    d = p["device"]
    return (
        "USB" in h
        or "VID:PID" in h
        or d.startswith("/dev/ttyUSB")
        or d.startswith("/dev/ttyACM")
        or d.lower().startswith("/dev/cu.usb")
    )


def probe_port(esp, port):
    """Ask esptool for the board's MAC. Returns dict or None."""
    cmd = esp["cmd"] + ["--port", port, "--baud", "115200", esptool_sub(esp, "read_mac", "read-mac")]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if r.returncode != 0:
        return None
    out = (r.stdout or "") + "\n" + (r.stderr or "")
    chip, mac = "", ""
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("Chip is "):
            chip = s[len("Chip is "):].split("(")[0].strip()
        elif s.startswith("Chip: "):
            chip = s[len("Chip: "):].split("(")[0].strip()
        if s.startswith("BASE MAC:"):
            mac = s.split(":", 1)[1].strip().lower()
        elif s.startswith("MAC:") and not mac:
            mac = s.split(":", 1)[1].strip().lower()
    if not mac and not chip:
        return None
    return {"port": port, "chip": chip, "mac": mac}


def choose_port(esp, interactive):
    ports = list_ports(esp)
    if not ports:
        die(
            "No serial ports found. Plug the board in with a USB cable that carries data.\n"
            "  On Windows you may need the CH340 or CP210x driver (see docs/BUILD.md)."
        )
    usb = [p for p in ports if is_usb_port(p)]
    cands = usb if usb else ports
    if len(cands) == 1:
        print("Checking %s ..." % cands[0]["device"], end="", flush=True)
        info = probe_port(esp, cands[0]["device"])
        if info:
            print(" %s %s" % (info["chip"] or "ESP board", info["mac"]))
            return info["port"]
        print(" no answer")
    else:
        print("Looking for a board:")
        found = []
        for p in cands:
            print("  %-16s " % p["device"], end="", flush=True)
            info = probe_port(esp, p["device"])
            if info:
                found.append(info)
                print("%s  %s" % (info["chip"] or "ESP board", info["mac"]))
            else:
                print("no answer")
        if len(found) == 1:
            return found[0]["port"]
        if found and interactive:
            labels = ["%-14s %s  %s" % (f["port"], f["chip"], f["mac"]) for f in found]
            print("More than one board answered:")
            for i, l in enumerate(labels):
                print("  %d) %s" % (i + 1, l))
            return found[ask_choice("Pick the port", len(labels), 0)]["port"]
        if found and not interactive:
            die(
                "More than one board answered (%s). Use --port to pick one."
                % ", ".join(f["port"] for f in found)
            )
    die(
        "No ESP board answered on %s.\n"
        "  - Close any serial monitor that is using the port.\n"
        "  - Some boards need BOOT held down while you plug them in, then let go.\n"
        "  - On Linux, check that your user may use the port (dialout group).\n"
        "  - Use --port to pick a port by hand (--list-ports shows them)."
        % ", ".join(p["device"] for p in cands)
    )


# ---- choices: board, version, manifest --------------------------------------

def resolve_board(args, interactive):
    if args.board:
        if args.board not in BOARD_LABELS:
            die("Unknown board '%s'. Use --list-boards to see the names." % args.board)
        return args.board
    if not interactive:
        die("No board given. Use --board NAME (--list-boards shows the names).")
    print("Boards:")
    for i, (env, label) in enumerate(BOARDS):
        print("  %2d) %-20s %s" % (i + 1, env, label))
    return BOARDS[ask_choice("Pick a board", len(BOARDS), None)][0]


def fetch_versions(site):
    d = http_json(site + "versions.json", 20)
    tags = []
    for v in d.get("versions", []):
        if v.get("tag"):
            tags.append((v["tag"], v.get("dir", "")))
    return tags


def resolve_version(args, interactive):
    """Returns (tag, base_url). base_url ends with '/' and holds the manifest."""
    site = norm_site(args.site)
    try:
        tags = fetch_versions(site)
    except Exception:
        tags = None

    if args.version and args.version != "latest":
        for t, d in (tags or []):
            if t == args.version:
                return t, site + d
        # Any other tag: take the files straight from that GitHub release.
        return args.version, "https://github.com/%s/releases/download/%s/" % (args.repo.strip("/"), args.version)

    if tags:
        chosen = tags[0]
        if interactive and len(tags) > 1:
            print("Versions:")
            for i, (t, _) in enumerate(tags):
                print("  %2d) %s%s" % (i + 1, t, "  (latest)" if i == 0 else ""))
            chosen = tags[ask_choice("Pick a version", len(tags), 0)]
        return chosen[0], site + chosen[1]

    if tags is None:
        print("Note: could not read %sversions.json; using the site's latest build." % site)
    return "latest", site


def find_boot_app0():
    """Find boot_app0.bin in the PlatformIO/pioarduino framework packages."""
    home = Path.home()
    roots = []
    core = os.environ.get("PLATFORMIO_CORE_DIR")
    if core:
        roots.append(Path(core) / "packages")
    roots += [home / ".platformio" / "packages", home / ".pioarduino" / "packages"]
    for root in roots:
        for pat in ("framework-arduinoespressif32*/tools/partitions/boot_app0.bin", "boot_app0.bin"):
            found = sorted(glob.glob(str(root / pat)))
            if found:
                return found[-1]
    return None


def pio_cmd():
    home = Path.home()
    for p in (
        home / ".platformio" / "penv" / "Scripts" / "pio.exe",
        home / ".platformio" / "penv" / "bin" / "pio",
    ):
        if p.exists():
            return [str(p)]
    w = shutil.which("pio") or shutil.which("platformio")
    return [w] if w else None


def build_local(board):
    cmd = pio_cmd()
    if not cmd:
        die("PlatformIO (pio) was not found. Install PlatformIO Core, or build with: pio run -e %s" % board)
    print("Building %s ..." % board)
    r = subprocess.run(cmd + ["run", "-e", board], cwd=str(Path(__file__).resolve().parent.parent))
    if r.returncode != 0:
        die("Build failed for '%s'." % board)


def local_flash_parts(board, interactive=False):
    """Parts and offsets for the build in this repo's .pio/build/<board>/."""
    root = Path(__file__).resolve().parent.parent
    build = root / ".pio" / "build" / board
    firmware = build / "firmware.bin"
    partitions = build / "partitions.bin"
    bootloader = build / "bootloader.bin"
    if interactive:
        missing = [p.name for p in (firmware, partitions, bootloader) if not p.exists()]
        if missing and ask_yes_no("The local build for '%s' is not there yet (%s). Build it now?"
                                  % (board, ", ".join(missing))):
            build_local(board)
    if not firmware.exists():
        die(
            "No local build for '%s' (%s not found).\n"
            "  Build it first:  pio run -e %s\n"
            "  Or flash a release from the web with --web." % (board, firmware, board)
        )
    for p in (partitions, bootloader):
        if not p.exists():
            die("The local build for '%s' is incomplete: %s not found.\n  Rebuild it: pio run -e %s" % (board, p.name, board))
    boot_app0 = find_boot_app0()
    if not boot_app0:
        die(
            "boot_app0.bin was not found in the PlatformIO framework packages.\n"
            "  Run one PlatformIO build first, or install the framework package."
        )
    if board in BOOT_AT_ZERO:
        boot_offset = 0x0
    elif board in BOOT_AT_2000:
        boot_offset = 0x2000
    else:
        boot_offset = 0x1000
    parts = [
        (boot_offset, bootloader),
        (0x8000, partitions),
        (0xe000, Path(boot_app0)),
        (0x10000, firmware),
    ]
    return [(offset, str(path), path.name) for offset, path in parts]


def load_manifest(base, board):
    url = base + "manifest-%s.json" % board
    try:
        return http_json(url, 30)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            die(
                "This version has no build for board '%s' (%s not found).\n"
                "Pick another version or board (--list-boards)." % (board, url)
            )
        die("Could not download %s: HTTP %s" % (url, e.code))
    except Exception as e:
        die("Could not download %s: %s" % (url, e))


# ---- main -------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(
        description="Flash a SquachWatch-CYD release to a board over USB.",
        epilog=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("-b", "--board", help="board name, e.g. cyd, cyd-fast, cyd-ili9341 (default: ask)")
    parser.add_argument("-v", "--version", help="release tag with --web, e.g. v1.55.2; default: latest")
    parser.add_argument("-p", "--port", help="serial port, e.g. COM4 on Windows or /dev/ttyUSB0 on Linux (default: find it)")
    parser.add_argument("--web", action="store_true", help="flash a released build from the web instead of the local build in .pio/build/<board>/")
    parser.add_argument("--site", default=DEFAULT_SITE, help="flasher site with versions.json and manifests (default: %(default)s)")
    parser.add_argument("--repo", default=DEFAULT_REPO, help="GitHub repo for versions the site does not keep (default: %(default)s)")
    parser.add_argument("--baud", type=int, default=460800, help="flash speed in baud (default: %(default)s)")
    parser.add_argument("--erase", action="store_true", help="erase the whole flash first; this removes the saved settings")
    parser.add_argument("--dry-run", action="store_true", help="download the files and print the esptool command, do not flash")
    parser.add_argument("--list-boards", action="store_true", help="print the board names and exit")
    parser.add_argument("--list-versions", action="store_true", help="print the versions on the site and exit")
    parser.add_argument("--list-ports", action="store_true", help="print the serial ports and exit")
    args = parser.parse_args()

    if args.list_boards:
        for env, label in BOARDS:
            print("%-20s %s" % (env, label))
        return

    if args.list_versions:
        site = norm_site(args.site)
        try:
            tags = fetch_versions(site)
        except Exception as e:
            die("Could not read %sversions.json: %s" % (site, e))
        for i, (t, _) in enumerate(tags):
            print("%s%s" % (t, "  (latest)" if i == 0 else ""))
        return

    if args.list_ports:
        esp = find_esptool()
        ports = list_ports(esp) if esp else native_ports()
        if not ports:
            print("No serial ports found.")
            return
        for p in ports:
            extra = ""
            if p.get("desc"):
                extra = "  " + p["desc"]
            if p.get("hwid"):
                extra += "  [%s]" % p["hwid"]
            print("%-16s%s" % (p["device"], extra))
        if not esp:
            print("Note: esptool was not found; install it with: python -m pip install esptool")
        return

    interactive = sys.stdin.isatty() and sys.stdout.isatty()
    board = resolve_board(args, interactive)

    esp = find_esptool()
    if not esp:
        die(
            "esptool was not found.\n"
            "  Install it with:  python -m pip install esptool\n"
            "  (on Linux use python3). Or set ESPTOOL_PYTHON to a Python that has esptool."
        )

    if args.web:
        tag, base = resolve_version(args, interactive)
        manifest = load_manifest(base, board)
        builds = manifest.get("builds") or []
        if not builds:
            die("The manifest for %s has no builds." % board)
        build = builds[0]
        parts = build.get("parts") or []
        if not parts:
            die("The manifest for %s has no parts to write." % board)
        family = (build.get("chipFamily") or "").upper()
        needs_v5 = family in ESPTOOL_NEEDS_V5
        print("Board:   %s%s" % (board, (" - " + manifest["name"]) if manifest.get("name") else ""))
        print("Version: %s (web)" % (manifest.get("version") or tag))
        print("Source:  %s" % base)
    else:
        if args.version or args.site != DEFAULT_SITE or args.repo != DEFAULT_REPO:
            die("--version, --site and --repo are for web releases. Add --web, or remove them to flash the local build.")
        local_parts_list = local_flash_parts(board, interactive)
        needs_v5 = board in NEEDS_V5
        firmware = local_parts_list[-1][1]
        print("Board:   %s - %s" % (board, BOARD_LABELS[board]))
        print("Version: local build (%s, %d bytes)" % (firmware, os.path.getsize(firmware)))

    if needs_v5 and esp["major"] < 5:
        die(
            "This board needs esptool 5 or newer; found %d.x.\n"
            "  Run: python -m pip install -U esptool" % esp["major"]
        )

    port = args.port
    if args.dry_run:
        port = port or "PORT"
        print("Port:    %s (dry run)" % port)
    elif port:
        print("Port:    %s" % port)
    else:
        port = choose_port(esp, interactive)
        print("Port:    %s" % port)

    tmp = tempfile.mkdtemp(prefix="squachwatch-") if args.web else None
    try:
        flash_args = []
        if args.web:
            print("Downloading %d file(s) ..." % len(parts))
            for part in parts:
                rel = part["path"].replace("\\", "/")
                name = os.path.basename(rel)
                dest = os.path.join(tmp, name)
                url = base + rel
                try:
                    size = http_download(url, dest)
                except urllib.error.HTTPError as e:
                    die("Could not download %s: HTTP %s" % (url, e.code))
                except Exception as e:
                    die("Could not download %s: %s" % (url, e))
                print("  %-34s %s" % (name, kb(size)))
                flash_args += [hex(int(part["offset"])), dest]
        else:
            print("Using local files:")
            for offset, path, name in local_parts_list:
                print("  %-34s %s  at 0x%x" % (name, kb(os.path.getsize(path)), offset))
                flash_args += [hex(offset), path]

        sub = esptool_sub(esp, "write_flash", "write-flash")
        cmd = esp["cmd"] + ["--port", port, "--baud", str(args.baud), sub]
        if args.erase:
            cmd.append("--erase-all")
        cmd += flash_args

        if args.dry_run:
            print("\nDry run. Command that would run:")
            print("  " + " ".join('"%s"' % c if " " in c else c for c in cmd))
            return

        print("\nFlashing %s on %s ..." % (board, port))
        r = subprocess.run(cmd)
        if r.returncode != 0:
            die(
                "esptool failed (exit %d).\n"
                "  - Close any serial monitor using the port.\n"
                "  - If the board does not answer, hold BOOT while you plug it in, then try again.\n"
                "  - If the screen stays white on a 2.8\" CYD, flash the other screen build (cyd or cyd-ili9341)."
                % r.returncode
            )
        print("\nDone. %s %s is on %s." % (board, (tag if args.web else "local build"), port))
    finally:
        if tmp:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
