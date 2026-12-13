"""Host tests for the bench tool tools/device/flipper.py: the parts that need no Flipper."""

import importlib.util
import io
import tempfile
import unittest
import zlib
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("device_flipper", ROOT / "tools/device/flipper.py")
flipper = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(flipper)

# A minimal valid beacon capture: the classic PCAP header and one 802.11 beacon record.
BSSID = bytes.fromhex("e848b848cae7")


def beacon_pcap():
    frame = (b"\x80\x00\x00\x00" + b"\xff" * 6 + BSSID + BSSID + b"\x00\x00" + b"\x00" * 8 +
             b"\x64\x00\x11\x04" + b"\x00\x04test" + b"\x01\x01\x82")
    header = bytes([0xd4, 0xc3, 0xb2, 0xa1, 2, 0, 4, 0]) + bytes(8) + \
        (2304).to_bytes(4, "little") + (105).to_bytes(4, "little")
    record = bytes(8) + len(frame).to_bytes(4, "little") + len(frame).to_bytes(4, "little")
    return header + record + frame


class ProtobufTest(unittest.TestCase):
    def test_varint_round_trip(self):
        for value in (0, 1, 127, 128, 300, 2 ** 32 + 5):
            encoded = flipper.encode_varint(value)
            self.assertEqual(flipper.decode_varint(encoded, 0), (value, len(encoded)))

    def test_truncated_varint_raises_index_error(self):
        with self.assertRaises(IndexError):
            flipper.decode_varint(b"\x80", 0)

    def test_main_message_carries_id_and_body(self):
        message = flipper.main_message(7, flipper.MAIN_SEND_INPUT_EVENT,
                                       flipper.input_event("ok", flipper.INPUT_SHORT))
        fields = flipper.decode_fields(message)
        self.assertEqual(fields[0], (flipper.MAIN_COMMAND_ID, 7))
        self.assertEqual(fields[1][0], flipper.MAIN_SEND_INPUT_EVENT)
        self.assertEqual(flipper.decode_fields(fields[1][1]),
                         [(1, flipper.INPUT_KEYS["ok"]), (2, flipper.INPUT_SHORT)])


class ScreenTest(unittest.TestCase):
    def test_pixel_layout_is_eight_rows_per_byte(self):
        frame = bytearray(1024)
        frame[128 * 2 + 5] = 0b00001000  # x=5, y=2*8+3
        self.assertEqual(flipper.frame_pixel(frame, 5, 19), 1)
        self.assertEqual(flipper.frame_pixel(frame, 5, 18), 0)
        self.assertEqual(flipper.frame_to_text(frame).splitlines()[19][5], "#")

    def test_png_has_the_scaled_size_and_valid_data(self):
        png = flipper.frame_to_png(bytes(1024), scale=2)
        self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertEqual(int.from_bytes(png[16:20], "big"), 256)
        self.assertEqual(int.from_bytes(png[20:24], "big"), 128)
        idat_length = int.from_bytes(png[33:37], "big")
        rows = zlib.decompress(png[41:41 + idat_length])
        self.assertEqual(len(rows), 128 * (1 + 256 * 3))


class LogTest(unittest.TestCase):
    def test_poll_requests_and_repeated_replies_are_hidden(self):
        lines = [
            "1 [D][AirRounds] uart tx @01 aa 01 00000002 round_status_mode",
            "2 [D][AirRounds] uart rx !01 aa 01 00000002 ok running none",
            "3 [D][AirRounds] uart tx @01 aa 02 00000002 round_status_mode",
            "4 [D][AirRounds] uart rx !01 aa 02 00000002 ok running none",
            "5 [D][AirRounds] uart rx !01 aa 03 00000002 ok finalizing none",
            "6 [D][AirRounds] uart tx @01 aa 04 00000002 round 0102030405060d",
            "6b [D][AirRounds] uart tx @01 aa 05 00000002 scan_read 0000000000000008 00",
            "7 [I][AirRounds] scan row=0 bssid=e848b848cae7 channel=13 name=x",
            "8 [I][Other] unrelated",
        ]

        class FakeDevice:
            def log(self, seconds, level, sink, before=()):
                for line in lines:
                    sink(line)

        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(flipper, "ARTIFACTS", Path(folder)), \
                mock.patch.object(flipper, "read_allowlist", return_value={BSSID.hex()}):
            out = io.StringIO()
            with redirect_stdout(out):
                flipper.record_log(FakeDevice(), 1, "debug", "AirRounds")
            printed = out.getvalue().splitlines()
            saved = next(Path(folder, "logs").glob("log-*.txt")).read_text().splitlines()
        self.assertEqual([line.split()[0] for line in printed[:-1]], ["2", "5", "6", "7"])
        self.assertTrue(printed[3].endswith("[owned]"))
        self.assertEqual(saved, lines)


class PullCheckTest(unittest.TestCase):
    def write_round(self, folder, size=None, bssid=BSSID.hex(), extra=(), state="complete",
                    outcome="saved"):
        pcap = beacon_pcap()
        name = "visit-627b9756f0fa2128-00000003.pcap"
        (folder / name).write_bytes(pcap)
        (folder / "session-627b9756f0fa2128-00000003.log").write_text(
            "format=airrounds-session-flipper-v1 dest=flipper\n"
            "firmware=0.3 app=0.3 mode=00 protocol=01\n"
            f"boot=627b9756f0fa2128 session=00000003 state={state} outcome={outcome} points=1\n"
            f"point=1 bssid={bssid} channel=13 outcome={outcome} "
            f"verified_file_size={size if size is not None else len(pcap)} pcap={name}\n")
        for leftover in extra:
            (folder / leftover).write_bytes(b"x")

    def check(self, owned=frozenset({BSSID.hex()}), **round_args):
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            self.write_round(folder, **round_args)
            with redirect_stdout(io.StringIO()):
                return flipper.check_pull(folder, set(owned))

    def test_a_clean_round_passes(self):
        self.assertEqual(self.check(), [])

    def test_a_size_mismatch_is_reported(self):
        self.assertTrue(any("journal says" in p for p in self.check(size=1)))

    def test_a_target_outside_the_allowlist_is_reported(self):
        problems = self.check(owned=set())
        self.assertTrue(any("not in owned-networks.txt" in p for p in problems))

    def test_a_failed_round_is_reported(self):
        problems = self.check(state="error", outcome="storage_error")
        self.assertTrue(any("state=error" in p for p in problems))
        self.assertTrue(any("storage_error" in p for p in problems))

    def test_a_round_without_a_saved_point_is_reported(self):
        problems = self.check(outcome="not_observed")
        self.assertTrue(any("no saved point" in p for p in problems))

    def test_a_leftover_part_file_is_reported(self):
        self.assertTrue(any("unfinished" in p for p in self.check(extra=("pull.part",))))

    def test_an_empty_pull_reports_the_missing_journal(self):
        with tempfile.TemporaryDirectory() as name, redirect_stdout(io.StringIO()):
            problems = flipper.check_pull(Path(name), None)
        self.assertEqual(len(problems), 1)
        self.assertIn("no session journal", problems[0])


class AllowlistTest(unittest.TestCase):
    def test_formats_and_comments(self):
        with tempfile.TemporaryDirectory() as name:
            path = Path(name, "owned.txt")
            path.write_text("# comment\nE8:48:B8:48:CA:E7 home\n\n02-00-00-00-00-01\n")
            with mock.patch.object(flipper, "ALLOWLIST", path):
                self.assertEqual(flipper.read_allowlist(), {"e848b848cae7", "020000000001"})
            with mock.patch.object(flipper, "ALLOWLIST", Path(name, "missing.txt")):
                self.assertIsNone(flipper.read_allowlist())


class PortTest(unittest.TestCase):
    def test_port_discovery(self):
        with mock.patch.object(flipper.glob, "glob", return_value=[]):
            with self.assertRaisesRegex(flipper.DeviceError, "no Flipper"):
                flipper.find_port(None)
        with mock.patch.object(flipper.glob, "glob", return_value=["/dev/a", "/dev/b"]):
            with self.assertRaisesRegex(flipper.DeviceError, "--port"):
                flipper.find_port(None)
        self.assertEqual(flipper.find_port("/dev/x"), "/dev/x")


class ScriptedCli(flipper.Flipper):
    """A Flipper CLI that answers `storage read_chunks` as firmware 1.5.1 does, with no port."""

    def __init__(self, content, chunk):  # pylint: disable=super-init-not-called
        self.buffer = b""
        self.in_rpc = False
        self.replies = []
        self.content = content
        self.chunk = chunk
        self.sent = 0

    def _write(self, data):
        if data.startswith(b"storage read_chunks"):
            # The echo, the size, and the prompt for the first chunk.
            self.replies.append(data.rstrip(b"\r") + b"\r\nSize: %d\r\nReady?\r\n" %
                                len(self.content))
        elif data == b"y":
            part = self.content[self.sent:self.sent + self.chunk]
            self.sent += len(part)
            done = self.sent >= len(self.content)
            self.replies.append(part + (flipper.PROMPT if done else b"Ready?\r\n"))

    def _fill(self, timeout):
        if self.replies:
            self.buffer += self.replies.pop(0)


class FileReadTest(unittest.TestCase):
    def test_a_read_returns_the_file_bytes_unshifted(self):
        content = beacon_pcap()
        self.assertGreater(len(content), 64)  # More than one chunk.
        self.assertEqual(ScriptedCli(content, 64).get("/ext/capture.pcap", 64), content)


if __name__ == "__main__":
    unittest.main()
