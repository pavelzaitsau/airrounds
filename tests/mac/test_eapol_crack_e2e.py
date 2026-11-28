"""End-to-end check that the active mode's capture is crackable: the beacon it now writes carries
the SSID, and the SSID plus the handshake is everything an attacker needs to recover the message-2
MIC. One test drives the Mac check; one reproduces the attacker's MIC derivation in pure Python, so
it needs no hashcat; one runs hashcat when it is installed.
"""

import hashlib
import hmac
import os
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from tests.fixtures import wpa_handshake as hs


TOOL = Path(__file__).resolve().parents[2] / "tools/mac/check_pcap.py"

# Known-answer vector, pinned to a constant hashcat has independently cracked to PASSPHRASE. It
# anchors the pure-Python proof to an external value, so a shared mistake in the fixture and the
# attacker derivation below cannot make the test pass against a wrong MIC.
KNOWN_PMK = "bc36b71e6bb0ab45ecc6e5bd9b1d595e4c96858aef227539b9f25262f2789633"
KNOWN_MIC = "1372cad55183f846393877aea2d4b09c"


def prf512(key, label, data):
    out = b""
    counter = 0
    while len(out) < 64:
        out += hmac.new(key, label + b"\x00" + data + bytes([counter]), hashlib.sha1).digest()
        counter += 1
    return out[:64]


def attacker_mic(passphrase, ssid):
    """Recompute the message-2 MIC the way a cracker does: derive the PMK from a candidate
    passphrase and the SSID read from the beacon, then the KCK, then the HMAC-SHA1-128 MIC over the
    message-2 EAPOL frame with its MIC field zeroed. The nonces and addresses come from the
    handshake frames the capture holds."""
    pmk = hashlib.pbkdf2_hmac("sha1", passphrase.encode(), ssid.encode(), 4096, 32)
    data = (min(hs.BSSID, hs.CLIENT) + max(hs.BSSID, hs.CLIENT) +
            min(hs.ANONCE, hs.SNONCE) + max(hs.ANONCE, hs.SNONCE))
    kck = prf512(pmk, b"Pairwise key expansion", data)[:16]
    return hmac.new(kck, hs.message2_eapol(), hashlib.sha1).digest()[:16]


def captured_mic():
    """The MIC carried in the captured message 2, taken from the hashcat hash line's first field."""
    return bytes.fromhex(hs.hash_line_22000().split("*")[2])


class CrackEndToEndTest(unittest.TestCase):
    def run_check(self, data):
        with TemporaryDirectory() as directory:
            capture = Path(directory) / "capture.pcap"
            capture.write_bytes(data)
            return subprocess.run(
                [sys.executable, str(TOOL), str(capture), "--eapol",
                 "--bssid", "94:83:c4:15:c7:97"],
                capture_output=True, text=True, check=False,
            )

    def test_leading_beacon_names_the_network_and_the_pair(self):
        result = self.run_check(hs.pcap(with_beacon=True))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("SSID hex " + hs.SSID.encode().hex(), result.stdout)
        self.assertIn("pairs M1+M2", result.stdout)

    def test_without_the_beacon_the_ssid_is_missing(self):
        # The same handshake with no beacon: the pair is still there, but the SSID is gone, which is
        # exactly what left the old captures uncrackable.
        result = self.run_check(hs.pcap(with_beacon=False))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("no beacon (SSID missing)", result.stdout)
        self.assertIn("pairs M1+M2", result.stdout)

    def test_the_beacon_ssid_recovers_the_handshake_mic(self):
        # The capture's MIC and the PMK match the known-answer constants hashcat has cracked.
        self.assertEqual(captured_mic().hex(), KNOWN_MIC)
        self.assertEqual(
            hashlib.pbkdf2_hmac("sha1", hs.PASSPHRASE.encode(), hs.SSID.encode(), 4096, 32).hex(),
            KNOWN_PMK)
        # The right passphrase and the beacon's SSID reproduce the captured MIC: the capture is
        # genuinely crackable.
        self.assertEqual(attacker_mic(hs.PASSPHRASE, hs.SSID), captured_mic())
        # A wrong passphrase does not, so the test is not vacuous.
        self.assertNotEqual(attacker_mic("wrongpass", hs.SSID), captured_mic())
        # The right passphrase with a wrong SSID does not either, which is why the beacon's SSID is
        # the part the fix adds to the capture.
        self.assertNotEqual(attacker_mic(hs.PASSPHRASE, "othernetwork"), captured_mic())

    # The live crack is slow (seconds on a GPU) and needs a usable compute backend, so it is opt-in:
    # set AIRROUNDS_HASHCAT=1 to run it. The pure-Python tests above already pin the same property.
    @unittest.skipUnless(os.environ.get("AIRROUNDS_HASHCAT") and shutil.which("hashcat"),
                         "set AIRROUNDS_HASHCAT=1 with hashcat installed to run the live crack")
    def test_hashcat_cracks_the_capture(self):
        with TemporaryDirectory() as directory:
            hash_file = Path(directory) / "hs.22000"
            words = Path(directory) / "words.txt"
            potfile = Path(directory) / "hashcat.pot"
            hash_file.write_text(hs.hash_line_22000() + "\n")
            words.write_text("wrongpass\n%s\nanother\n" % hs.PASSPHRASE)
            common = ["hashcat", "-m", "22000", "--potfile-path", str(potfile)]
            crack = subprocess.run(common + ["-a", "0", str(hash_file), str(words)],
                                   capture_output=True, text=True, check=False, timeout=300)
            if "No devices found" in crack.stdout + crack.stderr:
                self.skipTest("hashcat found no usable compute backend")
            shown = subprocess.run(common + [str(hash_file), "--show"],
                                   capture_output=True, text=True, check=False, timeout=60)
            self.assertTrue(shown.stdout.strip().endswith(":" + hs.PASSPHRASE), shown.stdout)


if __name__ == "__main__":
    unittest.main()
