#!/usr/bin/env python3
"""Flasher for the HUMAN SENSING companion firmware (companion/ project).

Flashes the build in companion/.pio/build/<env>/ over USB. Needs Python 3.8+
and esptool. Use the same script for every helper board.

    python tools/flash_companion.py                    asks for board and port
    python tools/flash_companion.py -e esp32dev -p COM5
    python tools/flash_companion.py -e heltec -p COM5
    python tools/flash_companion.py -e lolin_s3 -p COM5
    python tools/flash_companion.py -e esp32dev --build   run pio run first
    python tools/flash_companion.py --list-ports
    python tools/flash_companion.py --dry-run

When the build is not there yet, the script asks whether to build it first
(same as --build, without the flag):
    pio run -d companion -e esp32dev
    pio run -d companion -e heltec
"""

import argparse
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import flash as base  # noqa: E402  (find_esptool, ports, probing)

# env -> (label, chip, bootloader offset)
BOARDS = [
    ("esp32dev", "Plain ESP32 DevKit (most ESP32 boards)", "esp32", 0x1000),
    ("heltec", "Heltec WiFi LoRa 32 V3 (ESP32-S3 + 128x64 OLED)", "esp32s3", 0x0),
    ("lolin_s2_mini", "LOLIN S2 Mini (ESP32-S2, 4MB flash)", "esp32s2", 0x1000),
    ("lolin_s2_pico", "LOLIN S2 Pico (ESP32-S2, 4MB flash)", "esp32s2", 0x1000),
    ("lolin_s3", "LOLIN S3 (ESP32-S3, 16MB flash)", "esp32s3", 0x0),
    ("lolin_s3_mini", "LOLIN S3 Mini (ESP32-S3, 4MB flash)", "esp32s3", 0x0),
    ("lolin_c3_mini", "LOLIN C3 Mini (ESP32-C3, 4MB flash)", "esp32c3", 0x0),
    ("esp32-s2-saola-1", "ESP32-S2-Saola-1 (ESP32-S2, 4MB flash)", "esp32s2", 0x1000),
    ("esp32-s3-devkitc-1", "ESP32-S3-DevKitC-1 (ESP32-S3, 8MB flash)", "esp32s3", 0x0),
    ("esp32-c3-devkitm-1", "ESP32-C3-DevKitM-1 (ESP32-C3, 4MB flash)", "esp32c3", 0x0),
]
BOARD_MAP = {env: (label, chip, off) for env, label, chip, off in BOARDS}

PIO = Path.home() / ".platformio" / "penv" / "Scripts" / "pio.exe"
PIO_POSIX = Path.home() / ".platformio" / "penv" / "bin" / "pio"
COMPANION = ROOT / "companion"


def pio_cmd():
    for p in (PIO, PIO_POSIX):
        if p.exists():
            return [str(p)]
    w = base.shutil.which("pio") or base.shutil.which("platformio")
    if w:
        return [w]
    return None


def build(env):
    cmd = pio_cmd()
    if not cmd:
        base.die("PlatformIO (pio) was not found. Install PlatformIO Core, or build with: pio run -d companion -e %s" % env)
    print("Building %s ..." % env)
    r = subprocess.run(cmd + ["run", "-d", str(COMPANION), "-e", env])
    if r.returncode != 0:
        base.die("Build failed for '%s'." % env)


def local_parts(env, boot_offset, interactive=False):
    build_dir = COMPANION / ".pio" / "build" / env
    firmware = build_dir / "firmware.bin"
    partitions = build_dir / "partitions.bin"
    bootloader = build_dir / "bootloader.bin"
    if interactive:
        missing = [p.name for p in (firmware, partitions, bootloader) if not p.exists()]
        if missing and base.ask_yes_no("The companion build for '%s' is not there yet (%s). Build it now?"
                                       % (env, ", ".join(missing))):
            build(env)
    if not firmware.exists():
        base.die(
            "No companion build for '%s' (%s not found).\n"
            "  Build it first:  pio run -d companion -e %s\n"
            "  Or add --build." % (env, firmware, env)
        )
    for p in (partitions, bootloader):
        if not p.exists():
            base.die(
                "The companion build for '%s' is incomplete: %s not found.\n"
                "  Rebuild it: pio run -d companion -e %s" % (env, p.name, env)
            )
    boot_app0 = base.find_boot_app0()
    if not boot_app0:
        base.die(
            "boot_app0.bin was not found in the PlatformIO framework packages.\n"
            "  Run one PlatformIO build first, or install the framework package."
        )
    parts = [
        (boot_offset, bootloader),
        (0x8000, partitions),
        (0xe000, Path(boot_app0)),
        (0x10000, firmware),
    ]
    return [(offset, str(path), path.name) for offset, path in parts]


def main():
    parser = argparse.ArgumentParser(
        description="Flash the HUMAN SENSING companion firmware to an ESP32 helper board.",
        epilog=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("-e", "--env", help="companion build: esp32dev, heltec, lolin_s2_mini, ... (default: ask)")
    parser.add_argument("-p", "--port", help="serial port, e.g. COM5 or /dev/ttyUSB0 (default: find it)")
    parser.add_argument("--build", action="store_true", help="run pio run -d companion -e <env> before flashing")
    parser.add_argument("--baud", type=int, default=460800, help="flash speed in baud (default: %(default)s)")
    parser.add_argument("--erase", action="store_true", help="erase the whole flash first; this removes the saved WiFi")
    parser.add_argument("--dry-run", action="store_true", help="print the esptool command, do not flash")
    parser.add_argument("--list-ports", action="store_true", help="print the serial ports and exit")
    args = parser.parse_args()

    if args.list_ports:
        esp = base.find_esptool()
        ports = base.list_ports(esp) if esp else base.native_ports()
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
    env = args.env
    if env:
        if env not in BOARD_MAP:
            base.die("Unknown companion build '%s'. Use one of: %s."
                     % (env, ", ".join(e for e, _, _, _ in BOARDS)))
    else:
        if not interactive:
            base.die("No build given. Use -e <build> (for example esp32dev or heltec).")
        print("Companion builds:")
        for i, (e, label, _, _) in enumerate(BOARDS):
            print("  %d) %-20s %s" % (i + 1, e, label))
        env = BOARDS[base.ask_choice("Pick a build", len(BOARDS), None)][0]

    if args.build:
        build(env)

    label, chip, boot_offset = BOARD_MAP[env]
    parts = local_parts(env, boot_offset, interactive)

    esp = base.find_esptool()
    if not esp:
        base.die(
            "esptool was not found.\n"
            "  Install it with:  python -m pip install esptool\n"
            "  (on Linux use python3). Or set ESPTOOL_PYTHON to a Python that has esptool."
        )

    port = args.port
    if args.dry_run:
        port = port or "PORT"
    elif not port:
        port = base.choose_port(esp, interactive)

    print("Board:   %s - %s" % (env, label))
    print("Port:    %s%s" % (port, " (dry run)" if args.dry_run else ""))
    print("Using companion build files:")
    flash_args = []
    for offset, path, name in parts:
        print("  %-34s %s  at 0x%x" % (name, base.kb(os.path.getsize(path)), offset))
        flash_args += [hex(offset), path]

    sub = base.esptool_sub(esp, "write_flash", "write-flash")
    cmd = esp["cmd"] + ["--chip", chip, "--port", port, "--baud", str(args.baud), sub]
    if args.erase:
        cmd.append("--erase-all")
    cmd += flash_args

    if args.dry_run:
        print("\nDry run. Command that would run:")
        print("  " + " ".join('"%s"' % c if " " in c else c for c in cmd))
        return

    print("\nFlashing companion %s on %s ..." % (env, port))
    r = subprocess.run(cmd)
    if r.returncode != 0:
        base.die(
            "esptool failed (exit %d).\n"
            "  - Close any serial monitor using the port.\n"
            "  - If the board does not answer, hold BOOT while you plug it in, then try again.\n"
            "  - On a Heltec board, check that it is the WiFi LoRa 32 V3 (ESP32-S3; the OLED pins are 17/18/21)."
            % r.returncode
        )
    print("\nDone. Companion firmware %s is on %s." % (env, port))


if __name__ == "__main__":
    main()
