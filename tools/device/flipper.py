#!/usr/bin/env python3
"""Drive a USB-connected Flipper Zero for AirRounds bench work, on the Python standard library only.

Every command opens the Flipper USB serial port, does one job, and closes the port. Run them one
at a time: two commands on one port at once corrupt each other. Close qFlipper and any `screen`
session on the port first. See docs/device-debugging.md for the bench procedure.

Commands:
  build [--all]             Build the app, or with --all the app and the board image.
  ports                     List Flipper serial ports.
  info                      Print the Flipper firmware and the app that runs now.
  cli TEXT                  Run one Flipper CLI command and print its output.
  ls PATH                   List a Flipper directory.
  put LOCAL REMOTE          Upload a file, then check its MD5 on the Flipper.
  get REMOTE LOCAL          Download a file.
  rm PATH                   Delete a Flipper file or an empty directory.
  app start|close|status    Start, close or query the AirRounds app.
  screen                    Save the Flipper screen as a PNG and print its path.
  press KEY...              Press buttons (up, down, left, right, ok, back), then save the screen.
  watch                     Save each new screen until the screen settles; print the last one.
  log                       Record the Flipper log (the app's UART lines at level debug).
  link                      Check that the board answers the app over UART (exit 0 if it does).
  deploy                    Upload the built app and board image, keep .bak copies, start the app.
  pull                      Download the Flipper-card captures and journals, then check them.
  clean-captures --yes      Delete the captures directory on the Flipper.
"""

import argparse
import datetime
import fcntl
import glob
import hashlib
import json
import os
import re
import select
import struct
import subprocess
import sys
import termios
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ARTIFACTS = ROOT / "artifacts" / "device"
ALLOWLIST = Path(__file__).resolve().parent / "owned-networks.txt"

APP_PATH = "/ext/apps/GPIO/airrounds.fap"
DATA_DIR = "/ext/apps_data/airrounds"
CAPTURES_DIR = DATA_DIR + "/captures"
BUILT_FAP = ROOT / "artifacts" / "quality" / "flipper" / "airrounds.fap"
RELEASE_DIR = ROOT / "artifacts" / "release"
TOOLS = Path(os.environ.get("AIRROUNDS_TOOLS", ROOT / ".airrounds-tools")).resolve()

PROMPT = b"\r\n>: "
ANSI_ESCAPE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
LOG_LEVELS = ("error", "warn", "info", "debug", "trace")
# macOS ioctl that sets modem lines. The Flipper CLI stays silent until the host asserts DTR.
TIOCMBIS = 0x8004746C
TIOCM_DTR_RTS = 0x002 | 0x004

SCREEN_WIDTH = 128
SCREEN_HEIGHT = 64
# Flipper RPC (flipperzero-protobuf, flipper.proto): fields of PB.Main and the GUI messages used.
MAIN_COMMAND_ID = 1
MAIN_COMMAND_STATUS = 2
MAIN_PING_REQUEST = 5
MAIN_PING_RESPONSE = 6
MAIN_STOP_SESSION = 19
MAIN_START_SCREEN_STREAM = 20
MAIN_STOP_SCREEN_STREAM = 21
MAIN_SCREEN_FRAME = 22
MAIN_SEND_INPUT_EVENT = 23
INPUT_KEYS = {"up": 0, "down": 1, "right": 2, "left": 3, "ok": 4, "back": 5}
INPUT_PRESS, INPUT_RELEASE, INPUT_SHORT, INPUT_LONG = 0, 1, 2, 3


class DeviceError(Exception):
    """A device step failed; the message says what to check."""


# --- Protocol buffers: the minimal wire format the Flipper RPC needs. -------------------------


def encode_varint(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def decode_varint(data, index):
    """Return (value, next index). Raises IndexError when data ends inside the varint."""
    shift = value = 0
    while True:
        byte = data[index]
        index += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, index


def encode_field(number, value):
    """Encode an int as a varint field and bytes as a length-delimited field."""
    if isinstance(value, int):
        return encode_varint(number << 3) + encode_varint(value)
    return encode_varint(number << 3 | 2) + encode_varint(len(value)) + value


def decode_fields(data):
    """Decode one message into a list of (field number, int or bytes)."""
    fields = []
    index = 0
    while index < len(data):
        key, index = decode_varint(data, index)
        number, wire = key >> 3, key & 7
        if wire == 0:
            value, index = decode_varint(data, index)
        elif wire == 2:
            length, index = decode_varint(data, index)
            value = data[index:index + length]
            index += length
        else:
            raise DeviceError(f"unexpected protobuf wire type {wire}")
        fields.append((number, value))
    return fields


def main_message(command_id, number, body=b""):
    return encode_field(MAIN_COMMAND_ID, command_id) + encode_field(number, body)


def input_event(key, kind):
    return encode_field(1, INPUT_KEYS[key]) + encode_field(2, kind)


# --- Screen frames. ---------------------------------------------------------------------------


def frame_pixel(frame, x, y):
    """The Flipper frame is 8 rows of 128 bytes; each byte holds 8 pixels top to bottom."""
    return (frame[(y // 8) * SCREEN_WIDTH + x] >> (y % 8)) & 1


def frame_to_png(frame, scale=4):
    """Return PNG bytes: lit pixels black on the Flipper orange, scaled for reading."""
    rows = bytearray()
    for y in range(SCREEN_HEIGHT * scale):
        rows.append(0)
        for x in range(SCREEN_WIDTH * scale):
            lit = frame_pixel(frame, x // scale, y // scale)
            rows += b"\x00\x00\x00" if lit else b"\xff\x8c\x1a"

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body +
                struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    header = struct.pack(">IIBBBBB", SCREEN_WIDTH * scale, SCREEN_HEIGHT * scale, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))


def frame_to_text(frame):
    """Return the screen as 64 lines of '#' and '.', for a reader without image support."""
    return "\n".join("".join("#" if frame_pixel(frame, x, y) else "." for x in range(SCREEN_WIDTH))
                     for y in range(SCREEN_HEIGHT))


# --- Serial port. -----------------------------------------------------------------------------


def find_port(requested):
    if requested:
        return requested
    ports = sorted(glob.glob("/dev/cu.usbmodemflip_*"))
    if len(ports) == 1:
        return ports[0]
    if not ports:
        raise DeviceError("no Flipper on USB: connect it, unlock it, and close qFlipper")
    raise DeviceError(f"several Flipper ports, pass --port: {', '.join(ports)}")


class Flipper:
    """One open Flipper USB serial port, in CLI mode until rpc() starts an RPC session."""

    def __init__(self, port):
        try:
            self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError as error:
            raise DeviceError(f"cannot open {port}: {error.strerror}; is qFlipper open?") from error
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = attrs[1] = attrs[3] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[4] = attrs[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        fcntl.ioctl(self.fd, TIOCMBIS, struct.pack("I", TIOCM_DTR_RTS))
        time.sleep(0.3)
        self.buffer = b""
        self.in_rpc = False
        self.next_id = 1
        self._write(b"\r")
        self._read_until(PROMPT, 5)
        self._drain(0.5)

    def close(self):
        if self.in_rpc:
            try:
                self._send_rpc(MAIN_STOP_SESSION)
                self._drain(0.3)
            except DeviceError:
                pass
        os.close(self.fd)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _fill(self, timeout):
        if select.select([self.fd], [], [], timeout)[0]:
            try:
                self.buffer += os.read(self.fd, 8192)
            except BlockingIOError:
                pass

    def _drain(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            self._fill(0.1)
        self.buffer = b""

    def _write(self, data):
        view = memoryview(data)
        while view:
            if not select.select([], [self.fd], [], 5)[1]:
                raise DeviceError("the Flipper stopped reading; replug USB")
            view = view[os.write(self.fd, view):]

    def _read_until(self, marker, timeout):
        deadline = time.time() + timeout
        while marker not in self.buffer:
            left = deadline - time.time()
            if left <= 0:
                tail = self.buffer[-200:].decode(errors="replace")
                raise DeviceError(f"no reply from the Flipper CLI within {timeout} s: {tail!r}")
            self._fill(left)
        head, _, self.buffer = self.buffer.partition(marker)
        return head

    def _read_exact(self, count, timeout):
        deadline = time.time() + timeout
        while len(self.buffer) < count:
            if time.time() > deadline:
                raise DeviceError("the Flipper stopped sending mid-transfer")
            self._fill(0.5)
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    # CLI mode.

    def cli(self, line, timeout=10):
        if self.in_rpc:
            raise DeviceError("the port is in an RPC session")
        self._write(line.encode() + b"\r")
        output = self._read_until(PROMPT, timeout).decode(errors="replace")
        # The first line is the echo of the command.
        return output.split("\r\n", 1)[1].replace("\r\n", "\n").rstrip("\n") if "\r\n" in output \
            else ""

    def md5(self, remote):
        result = self.cli(f"storage md5 {remote}", 60).strip()
        return result if re.fullmatch(r"[0-9a-f]{32}", result) else None

    def put(self, local, remote, chunk=4096):
        data = Path(local).read_bytes()
        self.cli(f"storage remove {remote}")
        for offset in range(0, len(data), chunk):
            piece = data[offset:offset + chunk]
            self._write(f"storage write_chunk {remote} {len(piece)}\r".encode())
            self._read_until(b"Ready", 10)
            self._read_until(b"\r\n", 2)
            self._write(piece)
            self._read_until(PROMPT, 20)
        if self.md5(remote) != hashlib.md5(data).hexdigest():
            raise DeviceError(f"MD5 mismatch after upload of {remote}; run the upload again")
        return len(data)

    def get(self, remote, chunk=1024):
        self._write(f"storage read_chunks {remote} {chunk}\r".encode())
        self._read_until(b"\r\n", 5)
        size_line = self._read_until(b"\r\n", 5).decode(errors="replace")
        if not size_line.startswith("Size:"):
            self._read_until(PROMPT, 5)
            raise DeviceError(f"cannot read {remote}: {size_line.strip()}")
        total = int(size_line.split(":", 1)[1])
        data = bytearray()
        while len(data) < total:
            # The CLI ends the prompt with a line break. Left in the buffer, it opened every
            # chunk, and the next prompt search discarded that chunk's last two bytes.
            self._read_until(b"Ready?\r\n", 10)
            self._write(b"y")
            data += self._read_exact(min(chunk, total - len(data)), 10)
        self._read_until(PROMPT, 5)
        return bytes(data)

    def list_dir(self, remote):
        """Return [(kind, name, size)] with kind 'D' or 'F', or None if the path does not exist."""
        output = self.cli(f"storage list {remote}")
        if "not exist" in output or "error" in output.lower():
            return None
        entries = []
        for line in output.splitlines():
            match = re.match(r"\s*\[([DF])\]\s+(.+?)(?:\s+(\d+)b)?\s*$", line)
            if match:
                entries.append((match.group(1), match.group(2), int(match.group(3) or 0)))
        return entries

    # RPC mode.

    def rpc(self):
        if not self.in_rpc:
            self._write(b"start_rpc_session\r")
            self._read_until(b"start_rpc_session\r\n", 5)
            self.in_rpc = True
            # The Flipper drops a request sent before its RPC handler runs, which loses the first
            # key of a press. A ping round trip waits until the session accepts requests.
            self._send_rpc(MAIN_PING_REQUEST, encode_field(1, b"airrounds"))
            for _ in range(10):
                if MAIN_PING_RESPONSE in dict(self._receive_rpc()):
                    break
            else:
                raise DeviceError("the Flipper RPC session did not answer a ping; replug USB")

    def stop_rpc(self):
        """End the RPC session and return the port to the CLI."""
        if self.in_rpc:
            self._send_rpc(MAIN_STOP_SESSION)
            self.in_rpc = False
            self._drain(0.5)
            self._write(b"\r")
            self._read_until(PROMPT, 5)
            self._drain(0.3)

    def log(self, seconds, level, sink, before=()):
        """Stream the Flipper log at level for seconds, passing each clean line to sink.

        The CLI lines in before go out in the same USB write as `log`, so the log starts a few
        milliseconds after the last of them instead of after a prompt round trip.
        """
        self.stop_rpc()
        self._write("".join(f"{line}\r" for line in before).encode() + f"log {level}\r".encode())
        deadline = time.time() + seconds
        while time.time() < deadline:
            self._fill(0.2)
            while b"\n" in self.buffer:
                line, _, self.buffer = self.buffer.partition(b"\n")
                text = ANSI_ESCAPE.sub("", line.decode(errors="replace")).strip()
                if text:
                    sink(text)
        # Ctrl-C ends `log` and returns the prompt.
        self._write(b"\x03")
        self._read_until(PROMPT, 5)
        self._drain(0.3)

    def _send_rpc(self, number, body=b""):
        message = main_message(self.next_id, number, body)
        self.next_id += 1
        self._write(encode_varint(len(message)) + message)

    def _receive_rpc(self, timeout=5):
        deadline = time.time() + timeout
        while True:
            try:
                length, start = decode_varint(self.buffer, 0)
                if len(self.buffer) >= start + length:
                    message = self.buffer[start:start + length]
                    self.buffer = self.buffer[start + length:]
                    return decode_fields(message)
            except IndexError:
                pass
            if time.time() > deadline:
                raise DeviceError("no RPC reply from the Flipper; replug USB")
            self._fill(0.2)

    def screen(self):
        """Return one 1024-byte frame of the current screen."""
        for frame in self.screen_stream(5):
            return frame
        raise DeviceError("no screen frame from the Flipper")

    def screen_stream(self, idle_timeout):
        """Yield frames as the Flipper redraws. Stops after idle_timeout seconds with no frame.

        The Flipper sends a frame on start and then on each redraw, so a static screen yields once.
        """
        self.rpc()
        self._send_rpc(MAIN_START_SCREEN_STREAM)
        try:
            while True:
                try:
                    message = dict(self._receive_rpc(idle_timeout))
                except DeviceError:
                    return
                status = message.get(MAIN_COMMAND_STATUS, 0)
                if status:
                    raise DeviceError(f"the Flipper refused the screen stream (status {status})")
                if MAIN_SCREEN_FRAME in message:
                    frame = dict(decode_fields(message[MAIN_SCREEN_FRAME])).get(1)
                    if frame is not None and len(frame) == SCREEN_WIDTH * SCREEN_HEIGHT // 8:
                        yield frame
        finally:
            self._send_rpc(MAIN_STOP_SCREEN_STREAM)
            self._drain(0.3)

    def press_cli(self, key, long=False, send=True):
        """Press a key through the CLI `input send`, which keeps the port in CLI mode for `log`.

        With send False, return the CLI lines instead of running them, for `log(before=...)`.
        """
        self.stop_rpc()
        lines = [f"input send {key} {kind}" for kind in ("press", "long" if long else "short",
                                                         "release")]
        if not send:
            return lines
        for line in lines:
            self.cli(line)
        return []

    def press(self, key, long=False):
        self.rpc()
        events = (INPUT_PRESS, INPUT_LONG if long else INPUT_SHORT, INPUT_RELEASE)
        for kind in events:
            self._send_rpc(MAIN_SEND_INPUT_EVENT, input_event(key, kind))
            if long and kind == INPUT_PRESS:
                time.sleep(0.6)
        self._drain(0.2)


# --- Commands. --------------------------------------------------------------------------------


def stamp():
    return datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")[:-3]


def save_screen(device, output, text):
    frame = device.screen()
    path = Path(output) if output else ARTIFACTS / "screens" / f"screen-{stamp()}.png"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(frame_to_png(frame))
    print(f"screen: {path}")
    if text:
        print(frame_to_text(frame))


def command_watch(device, args):
    """Save changed screens until the screen stays the same for --stable seconds or --timeout ends.

    A progress counter redraws ten times a second, so a changed screen is saved at most once per
    --every seconds. The last screen is always saved.
    """
    folder = ARTIFACTS / "screens" / f"watch-{stamp()}"
    folder.mkdir(parents=True, exist_ok=True)
    start = last_change = time.time()
    state = {"frame": None, "saved": None, "saved_at": 0.0, "path": None}

    def save(frame, when):
        path = folder / f"{when - start:07.1f}s.png"
        path.write_bytes(frame_to_png(frame))
        state.update(saved=frame, saved_at=when, path=path)
        print(f"{when - start:6.1f} s: {path}", flush=True)

    def finished():
        now = time.time()
        return now - last_change >= args.stable or now - start >= args.timeout

    while not finished():
        # The stream ends after 1 s without a redraw; reopening it yields the current screen.
        for frame in device.screen_stream(1.0):
            now = time.time()
            if frame != state["frame"]:
                state["frame"], last_change = frame, now
            if frame != state["saved"] and now - state["saved_at"] >= args.every:
                save(frame, now)
            if finished():
                break
    if state["frame"] is not None and state["frame"] != state["saved"]:
        save(state["frame"], time.time())
    elapsed = time.time() - start
    reason = "timeout" if elapsed >= args.timeout else f"no change for {args.stable:g} s"
    print(f"watch ended after {elapsed:.1f} s: {reason}")
    print(f"last screen: {state['path']}")


SCAN_ROW = re.compile(r"scan row=\d+ bssid=([0-9a-f]{12}) ")
POLL_REQUEST = re.compile(r"uart tx @\S+ \S+ \S+ \S+ (status|round_status\S*|scan_read( \S+)*)$")
REPLY_BODY = re.compile(r"uart rx !\S+ \S+ \S+ \S+ (.*)$")


def mark_owned(line, owned):
    """Append [owned] to a scan-row line whose BSSID is in the allowlist."""
    row = SCAN_ROW.search(line)
    return line + " [owned]" if row and row.group(1) in owned else line


def record_log(device, seconds, level, match, show_all=False, before=()):
    """Write the Flipper log to artifacts/device/logs/ and print the lines that contain match.

    Unless show_all, the printout skips status-poll requests and any reply identical to the
    previous one, so a round reads as its state changes. The file keeps every line.
    """
    path = ARTIFACTS / "logs" / f"log-{stamp()}.txt"
    path.parent.mkdir(parents=True, exist_ok=True)
    owned = read_allowlist() or set()
    last_reply = [None]
    with path.open("w") as out:
        def sink(line):
            out.write(line + "\n")
            out.flush()
            if match and match not in line:
                return
            if not show_all:
                if POLL_REQUEST.search(line):
                    return
                reply = REPLY_BODY.search(line)
                if reply:
                    if reply.group(1) == last_reply[0]:
                        return
                    last_reply[0] = reply.group(1)
            print(mark_owned(line, owned), flush=True)
        device.log(seconds, level, sink, before)
    print(f"log: {path}")


def summarize_link(lines):
    """Return (ok, text) for the UART lines of a short log: does the board answer the app?"""
    sent = [line for line in lines if "uart tx " in line]
    replies = [line for line in lines if "uart rx " in line]
    if not sent:
        return False, ("no UART traffic: the AirRounds app is not running, or the log level is "
                       "below debug (run `app start`)")
    if not replies:
        return False, (f"the app sent {len(sent)} requests and the board answered none: check the "
                       "Devboard seating on the GPIO header and that the board has power")
    last = replies[-1].split("uart rx ", 1)[1].split()
    # A reply is: !<version> <boot> <request> <scope> <code> ...
    code = last[4] if len(last) > 4 else "?"
    return True, (f"board answers: {len(replies)} replies to {len(sent)} requests; "
                  f"boot={last[1] if len(last) > 1 else '?'} last code={code} "
                  f"last reply: {' '.join(last[4:12])}")


def command_link(device, args):
    lines = []
    device.log(args.seconds, "debug", lambda line: lines.append(line) if "AirRounds" in line
               else None)
    ok, text = summarize_link(lines)
    print(("link: OK, " if ok else "link: FAILED, ") + text)
    return 0 if ok else 1


def app_status(device):
    return device.cli("loader info")


def app_start(device):
    if "AirRounds" in app_status(device):
        print("AirRounds already runs")
        return
    output = device.cli(f"loader open {APP_PATH}", 15)
    if output.strip():
        print(output)
    time.sleep(1.5)
    status = app_status(device)
    print(status)
    if "AirRounds" not in status:
        raise DeviceError("AirRounds did not start; check that the app is on the Flipper (deploy)")


def app_close(device):
    status = app_status(device)
    if "No application" in status:
        print("no app runs")
        return
    print(device.cli("loader close"))


def upload_with_backup(device, local, remote):
    device.cli(f"storage remove {remote}.bak")
    device.cli(f"storage rename {remote} {remote}.bak")
    size = device.put(local, remote)
    print(f"uploaded {remote} ({size} bytes, MD5 checked; previous copy {remote}.bak)")


def command_deploy(device, args):
    files = [(BUILT_FAP, APP_PATH)]
    if not args.app_only:
        files += [(RELEASE_DIR / "airrounds.manifest", DATA_DIR + "/airrounds.manifest"),
                  (RELEASE_DIR / "airrounds.bin", DATA_DIR + "/airrounds.bin")]
    missing = [str(local) for local, _ in files if not local.is_file()]
    if missing:
        raise DeviceError("build first (see docs/device-debugging.md, Build): missing " +
                          ", ".join(missing))
    app_close(device)
    device.cli(f"storage mkdir {DATA_DIR}")
    for local, remote in files:
        upload_with_backup(device, local, remote)
    app_start(device)
    if not args.app_only:
        print("The board still runs its old firmware: flash it from the app "
              "(docs/device-debugging.md, Flash the board).")


def read_allowlist():
    """Return the set of owned BSSIDs (12 lowercase hex digits), or None if the file is absent."""
    if not ALLOWLIST.is_file():
        return None
    owned = set()
    for line in ALLOWLIST.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            owned.add(line.split()[0].replace(":", "").replace("-", "").lower())
    return owned


def parse_journal(text):
    """Return (header fields, [point fields]) from a Flipper session journal."""
    header, points = {}, []
    for line in text.splitlines():
        fields = dict(item.split("=", 1) for item in line.split() if "=" in item)
        if "point" in fields:
            points.append(fields)
        else:
            header.update(fields)
    return header, points


def check_pull(folder, owned):
    """Check the downloaded captures and journals. Return a list of problems."""
    problems = []
    journals = sorted(folder.glob("session-*.log"))
    pcaps = sorted(folder.glob("*.pcap"))
    if not journals:
        problems.append("no session journal (session-*.log) on the Flipper card")
    for journal in journals:
        header, points = parse_journal(journal.read_text())
        print(f"{journal.name}: state={header.get('state')} outcome={header.get('outcome')} "
              f"points={header.get('points')} firmware={header.get('firmware')}")
        if header.get("format") != "airrounds-session-flipper-v1":
            problems.append(f"{journal.name}: unknown format {header.get('format')!r}")
        if str(len(points)) != header.get("points"):
            problems.append(f"{journal.name}: header says {header.get('points')} points, "
                            f"found {len(points)} point lines")
        # A round the board failed (an err ack, a pull timeout, a radio fault) must not pass.
        if header.get("state") == "error":
            problems.append(f"{journal.name}: the round ended in state=error "
                            f"(outcome={header.get('outcome')})")
        if not any(point.get("outcome") == "saved" for point in points):
            problems.append(f"{journal.name}: no saved point, so nothing was captured")
        for point in points:
            bssid = point.get("bssid", "")
            pretty = ":".join(bssid[i:i + 2] for i in range(0, len(bssid), 2))
            print(f"  point {point.get('point')}: outcome={point.get('outcome')} "
                  f"pcap={point.get('pcap')} size={point.get('verified_file_size')}")
            if owned is not None and bssid not in owned:
                problems.append(f"point {point.get('point')} targets {pretty}, which is not in "
                                f"{ALLOWLIST.name}: stop and ask the author")
            if point.get("outcome", "").endswith("_error"):
                problems.append(f"{journal.name}: point {point.get('point')} ended in "
                                f"{point.get('outcome')}")
            if point.get("outcome") != "saved":
                continue
            pcap = folder / point.get("pcap", "-")
            if not pcap.is_file():
                problems.append(f"{journal.name}: point {point.get('point')} is saved but "
                                f"{pcap.name} is missing")
                continue
            if str(pcap.stat().st_size) != point.get("verified_file_size"):
                problems.append(f"{pcap.name}: {pcap.stat().st_size} bytes, journal says "
                                f"{point.get('verified_file_size')}")
            check = subprocess.run([sys.executable, str(ROOT / "tools/mac/check_pcap.py"),
                                    str(pcap), "--bssid", pretty],
                                   capture_output=True, text=True, check=False)
            print(f"  check_pcap {pcap.name}: {check.stdout.strip() or check.stderr.strip()}")
            if check.returncode != 0:
                problems.append(f"{pcap.name}: check_pcap exit {check.returncode}")
    journaled = {p.get("pcap") for j in journals for p in parse_journal(j.read_text())[1]}
    for pcap in pcaps:
        if pcap.name not in journaled:
            problems.append(f"{pcap.name}: no journal line names this capture")
    for leftover in folder.glob("*.part"):
        problems.append(f"{leftover.name}: an unfinished transfer was left on the card")
    return problems


def command_pull(device, args):
    entries = device.list_dir(CAPTURES_DIR)
    if entries is None:
        raise DeviceError(f"{CAPTURES_DIR} does not exist: no Flipper-card round has finished")
    folder = Path(args.dest) if args.dest else ARTIFACTS / f"pull-{stamp()}"
    folder.mkdir(parents=True, exist_ok=True)
    for kind, name, _ in entries:
        if kind == "F":
            (folder / name).write_bytes(device.get(f"{CAPTURES_DIR}/{name}"))
            print(f"downloaded {name}")
    print(f"pull: {folder}")
    owned = read_allowlist()
    if owned is None:
        print(f"warning: {ALLOWLIST} is missing, so the targets are not checked against it")
    problems = check_pull(folder, owned)
    for problem in problems:
        print(f"PROBLEM: {problem}")
    print("pull check: " + ("FAILED" if problems else "passed"))
    return 1 if problems else 0


def command_clean(device, args):
    if not args.yes:
        raise DeviceError("clean-captures deletes every capture on the Flipper card; add --yes")
    entries = device.list_dir(CAPTURES_DIR) or []
    for kind, name, _ in entries:
        if kind == "F":
            device.cli(f"storage remove {CAPTURES_DIR}/{name}")
    device.cli(f"storage remove {CAPTURES_DIR}")
    print(f"deleted {len(entries)} entries and {CAPTURES_DIR}")


def command_build(args):
    """Build the app (about 30 s), or with --all the app and the board image (about 5 min)."""
    if args.all:
        for script in ("tools/quality/embedded.py", "tools/ci/package-release.py"):
            print(f"+ {script}", flush=True)
            if subprocess.run([sys.executable, str(ROOT / script)], check=False).returncode:
                raise DeviceError(f"{script} failed; read its output above")
        print(f"built {BUILT_FAP} and {RELEASE_DIR / 'airrounds.bin'}")
        return
    ufbt = TOOLS / "flipper" / "venv" / "bin" / "ufbt"
    if not ufbt.is_file():
        raise DeviceError(f"{ufbt} is missing; run tools/ci/setup-toolchain.sh")
    environment = dict(os.environ, UFBT_HOME=str(TOOLS / "flipper" / "ufbt"))
    result = subprocess.run([str(ufbt)], cwd=ROOT / "flipper", env=environment,
                            capture_output=True, text=True, check=False)
    if result.returncode:
        print(result.stdout[-4000:] + result.stderr[-4000:])
        raise DeviceError("the app build failed; the compiler output is above")
    BUILT_FAP.parent.mkdir(parents=True, exist_ok=True)
    BUILT_FAP.write_bytes((ROOT / "flipper" / "dist" / "airrounds.fap").read_bytes())
    print(f"built {BUILT_FAP}")


def run(args):
    if args.command == "build":
        command_build(args)
        return 0
    if args.command == "ports":
        print("\n".join(sorted(glob.glob("/dev/cu.usbmodemflip_*"))) or "no Flipper port")
        return 0
    with Flipper(find_port(args.port)) as device:
        if args.command == "info":
            info = device.cli("device_info")
            for key in ("hardware_name", "firmware_version", "firmware_api_major",
                        "firmware_api_minor"):
                match = re.search(rf"^{key}\s*:\s*(.*)$", info, re.MULTILINE)
                print(f"{key}: {match.group(1).strip() if match else '?'}")
            print(app_status(device))
        elif args.command == "cli":
            print(device.cli(args.text, args.timeout))
        elif args.command == "ls":
            entries = device.list_dir(args.path)
            if entries is None:
                raise DeviceError(f"{args.path} does not exist")
            for kind, name, size in entries:
                print(f"{kind} {size:>9} {name}")
        elif args.command == "put":
            print(f"uploaded {args.remote} ({device.put(args.local, args.remote)} bytes, MD5 ok)")
        elif args.command == "get":
            data = device.get(args.remote)
            Path(args.local).write_bytes(data)
            print(f"downloaded {args.local} ({len(data)} bytes)")
        elif args.command == "rm":
            print(device.cli(f"storage remove {args.path}") or f"deleted {args.path}")
        elif args.command == "app":
            {"start": app_start, "close": app_close,
             "status": lambda d: print(app_status(d))}[args.action](device)
        elif args.command == "screen":
            time.sleep(args.after)
            save_screen(device, args.output, args.text)
        elif args.command == "press":
            last_key = []
            for index, key in enumerate(args.keys):
                if not args.log:
                    device.press(key, long=args.long)
                elif index < len(args.keys) - 1:
                    device.press_cli(key, long=args.long)
                else:
                    # The last key goes out in one write with `log`, so the log catches what the
                    # app writes when it handles the key.
                    last_key = device.press_cli(key, long=args.long, send=False)
                    break
                time.sleep(args.gap)
            if args.log:
                record_log(device, args.log, args.level, args.match, args.all, last_key)
            elif not args.no_screen:
                time.sleep(args.after)
                save_screen(device, None, args.text)
        elif args.command == "link":
            return command_link(device, args)
        elif args.command == "log":
            record_log(device, args.seconds, args.level, args.match, args.all)
        elif args.command == "watch":
            command_watch(device, args)
        elif args.command == "deploy":
            command_deploy(device, args)
        elif args.command == "pull":
            return command_pull(device, args)
        elif args.command == "clean-captures":
            command_clean(device, args)
    return 0


def parser():
    cli = argparse.ArgumentParser(description=__doc__,
                                  formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("--port", help="the Flipper serial port; found automatically if only one")
    commands = cli.add_subparsers(dest="command", required=True)
    commands.add_parser("ports")
    build = commands.add_parser("build")
    build.add_argument("--all", action="store_true",
                       help="also build the board firmware and the release image")
    commands.add_parser("info")
    raw = commands.add_parser("cli")
    raw.add_argument("text")
    raw.add_argument("--timeout", type=float, default=10)
    commands.add_parser("ls").add_argument("path")
    put = commands.add_parser("put")
    put.add_argument("local")
    put.add_argument("remote")
    get = commands.add_parser("get")
    get.add_argument("remote")
    get.add_argument("local")
    commands.add_parser("rm").add_argument("path")
    commands.add_parser("app").add_argument("action", choices=("start", "close", "status"))
    screen = commands.add_parser("screen")
    screen.add_argument("-o", "--output", help="PNG path; default artifacts/device/screens/")
    screen.add_argument("--after", type=float, default=0, help="wait this many seconds first")
    screen.add_argument("--text", action="store_true", help="also print the screen as text")
    press = commands.add_parser("press")
    press.add_argument("keys", nargs="+", choices=sorted(INPUT_KEYS))
    press.add_argument("--long", action="store_true", help="hold each key (a long press)")
    press.add_argument("--gap", type=float, default=0.3, help="seconds between keys")
    press.add_argument("--after", type=float, default=0.5,
                       help="seconds to wait before the screenshot")
    press.add_argument("--no-screen", action="store_true", help="skip the screenshot")
    press.add_argument("--text", action="store_true", help="also print the screen as text")
    press.add_argument("--log", type=float, default=0, metavar="SECONDS",
                       help="after the keys, record the Flipper log this long (no screenshot)")
    press.add_argument("--level", choices=LOG_LEVELS, default="debug")
    press.add_argument("--match", default="AirRounds",
                       help="print only log lines containing this text; the file keeps all")
    press.add_argument("--all", action="store_true",
                       help="print every log line, status polls included")
    link = commands.add_parser("link")
    link.add_argument("--seconds", type=float, default=3)
    log = commands.add_parser("log")
    log.add_argument("--seconds", type=float, default=30)
    log.add_argument("--level", choices=LOG_LEVELS, default="debug")
    log.add_argument("--match", default="AirRounds",
                     help="print only lines containing this text; the file keeps all")
    log.add_argument("--all", action="store_true", help="print every line, status polls included")
    watch = commands.add_parser("watch")
    watch.add_argument("--every", type=float, default=2,
                       help="save a changed screen at most once per this many seconds")
    watch.add_argument("--stable", type=float, default=30,
                       help="stop once the screen stays the same this many seconds")
    watch.add_argument("--timeout", type=float, default=120, help="stop after this many seconds")
    deploy = commands.add_parser("deploy")
    deploy.add_argument("--app-only", action="store_true",
                        help="upload the app only, not the board image")
    pull = commands.add_parser("pull")
    pull.add_argument("--dest", help="download folder; default artifacts/device/pull-<time>/")
    clean = commands.add_parser("clean-captures")
    clean.add_argument("--yes", action="store_true", help="confirm the deletion")
    return cli


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        return run(args)
    except DeviceError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
