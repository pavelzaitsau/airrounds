#!/usr/bin/env python3
"""Flash the AirRounds board image onto the ESP32-S2 Devboard over its own USB-C port.

This is the bench path. It writes at 921600 baud in about 15 s and lets esptool check the
written flash against the image hash. The Flipper app flasher stays the path without a Mac.

Before you run it, put the board into the ROM loader: connect the Devboard USB-C to the Mac, hold
BOOT, tap RESET, release BOOT. Only a person can do this; no GPIO reaches BOOT or RESET.

  python3 tools/device/flash_board.py            # flash artifacts/release/airrounds.bin
  python3 tools/device/flash_board.py --port /dev/cu.usbmodem01

Exit codes: 0 flashed and verified, 1 esptool failed, 2 setup problem (no image, no port).
"""

import argparse
import glob
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = Path(os.environ.get("AIRROUNDS_TOOLS", ROOT / ".airrounds-tools")).resolve()
ESPTOOL = TOOLS / "arduino" / "venv" / "bin" / "esptool.py"
RELEASE = ROOT / "artifacts" / "release"


def board_ports():
    """USB serial ports that are not a Flipper. The ESP32-S2 ROM loader appears as usbmodem*."""
    return sorted(port for port in glob.glob("/dev/cu.usbmodem*") if "flip_" not in port)


def check_image(image, manifest):
    """Return the manifest offset after checking the image against the manifest size and MD5."""
    if not image.is_file() or not manifest.is_file():
        raise SystemExit("error: no release image; build it first (docs/device-debugging.md, Build)")
    expected = json.loads(manifest.read_text())["image"]
    data = image.read_bytes()
    if len(data) != expected["size"] or hashlib.md5(data).hexdigest() != expected["md5"]:
        raise SystemExit(f"error: {image} does not match {manifest}; build again")
    return int(expected.get("offset", 0))


def main():
    cli = argparse.ArgumentParser(description=__doc__,
                                  formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("--port", help="the Devboard port; found automatically if only one")
    cli.add_argument("--image", default=str(RELEASE / "airrounds.bin"))
    cli.add_argument("--manifest", default=str(RELEASE / "airrounds.manifest"))
    args = cli.parse_args()

    offset = check_image(Path(args.image), Path(args.manifest))
    if not ESPTOOL.is_file():
        print(f"error: {ESPTOOL} is missing; run tools/ci/setup-toolchain.sh", file=sys.stderr)
        return 2
    ports = [args.port] if args.port else board_ports()
    if len(ports) != 1:
        found = ", ".join(ports) or "none"
        print(f"error: need exactly one Devboard port, found {found}. Connect the Devboard USB-C, "
              "hold BOOT, tap RESET, release BOOT, then run again (or pass --port).",
              file=sys.stderr)
        return 2
    command = [str(ESPTOOL), "--chip", "esp32s2", "--port", ports[0], "--baud", "921600",
               "--before", "no_reset", "--after", "no_reset",
               "write_flash", "--flash_mode", "keep", "--flash_size", "keep",
               hex(offset), args.image]
    print("+ " + " ".join(command), flush=True)
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        print("flash: FAILED. Put the board into the ROM loader again (hold BOOT, tap RESET, "
              "release BOOT) and rerun.", file=sys.stderr)
        return 1
    print("flash: passed (esptool verified the hash). Tap RESET on the Devboard to start the new "
          "firmware, then reconnect it to the Flipper.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
