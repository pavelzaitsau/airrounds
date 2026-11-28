"""Synthesize a valid WPA2-PSK handshake the way the active mode now saves it: the target's
beacon as the first record, then the EAPOL-Key frames. The beacon carries the SSID, which an
attacker tool needs to derive the PMK; without it the capture is uncrackable. Everything here is
generated from a known passphrase, so a test can confirm the capture is genuinely crackable
(the SSID from the beacon plus the handshake recomputes the message-2 MIC) without a real network.

The crypto is standard WPA2-PSK, CCMP, key descriptor version 2 (HMAC-SHA1-128 MIC):
PMK = PBKDF2(HMAC-SHA1, passphrase, SSID, 4096, 32); PTK = PRF-512(PMK, "Pairwise key expansion",
min(AA,SPA) | max(AA,SPA) | min(ANonce,SNonce) | max(ANonce,SNonce)); KCK = PTK[0:16]; the MIC is
HMAC-SHA1(KCK, EAPOL frame with the MIC field zeroed)[0:16].
"""

import hashlib
import hmac
import struct

SSID = "teleport"
PASSPHRASE = "cavemanpass"
BSSID = bytes.fromhex("9483c415c797")
CLIENT = bytes.fromhex("9e8bcae1728b")
ANONCE = bytes(range(32))
SNONCE = bytes(range(100, 132))
# RSN information element for WPA2-PSK with CCMP, as a client sends in message 2.
RSN_IE = bytes.fromhex("30140100000fac040100000fac040100000fac020000")
CHANNEL = 6


def pmk():
    return hashlib.pbkdf2_hmac("sha1", PASSPHRASE.encode(), SSID.encode(), 4096, 32)


def _prf512(key, label, data):
    out = b""
    counter = 0
    while len(out) < 64:
        out += hmac.new(key, label + b"\x00" + data + bytes([counter]), hashlib.sha1).digest()
        counter += 1
    return out[:64]


def kck():
    data = (min(BSSID, CLIENT) + max(BSSID, CLIENT) +
            min(ANONCE, SNONCE) + max(ANONCE, SNONCE))
    return _prf512(pmk(), b"Pairwise key expansion", data)[:16]


def eapol_body(key_info, nonce, *, mic=b"\x00" * 16, key_data=b"", replay=1, key_len=16):
    body = bytes([0x02])                       # descriptor type: RSN
    body += struct.pack(">H", key_info)
    body += struct.pack(">H", key_len)
    body += struct.pack(">Q", replay)
    body += nonce                              # 32 bytes
    body += b"\x00" * 16                        # key IV
    body += b"\x00" * 8                         # key RSC
    body += b"\x00" * 8                         # key ID / reserved
    body += mic                                # 16 bytes
    body += struct.pack(">H", len(key_data))
    body += key_data
    return body


def dot1x(body):
    return bytes([0x02, 0x03]) + struct.pack(">H", len(body)) + body


def _dot11(fc1, addr1, addr2, addr3, payload):
    header = bytes([0x08, fc1, 0, 0]) + addr1 + addr2 + addr3 + bytes([0, 0])
    llc_snap = b"\xaa\xaa\x03\x00\x00\x00\x88\x8e"
    return header + llc_snap + payload


def beacon():
    frame = bytearray(36)
    frame[0] = 0x80
    frame[4:10] = b"\xff" * 6                   # broadcast destination
    frame[10:16] = BSSID                        # source
    frame[16:22] = BSSID                        # BSSID
    frame[32] = 0x64                            # beacon interval 100 TU
    frame[34] = 0x11                            # capability: ESS + Privacy (infrastructure, WPA)
    ssid = SSID.encode()
    frame += bytes([0, len(ssid)]) + ssid
    frame += bytes([1, 4, 0x82, 0x84, 0x8b, 0x96])  # supported rates
    frame += bytes([3, 1, CHANNEL])            # DS parameter set
    return bytes(frame)


def message1():
    # AP to client (FromDS): ANonce, no MIC.
    return _dot11(0x02, CLIENT, BSSID, BSSID, dot1x(eapol_body(0x008a, ANONCE)))


def message2_eapol(mic=b"\x00" * 16):
    return dot1x(eapol_body(0x010a, SNONCE, mic=mic, key_data=RSN_IE))


def message2():
    # Client to AP (ToDS): SNonce, RSN IE, and the MIC over the message-2 EAPOL frame.
    mic = hmac.new(kck(), message2_eapol(), hashlib.sha1).digest()[:16]
    return _dot11(0x01, BSSID, CLIENT, BSSID, message2_eapol(mic))


def records(*, with_beacon=True):
    frames = [beacon()] if with_beacon else []
    return frames + [message1(), message2()]


def pcap(*, with_beacon=True):
    out = struct.pack("<IHHIIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 105)
    for index, frame in enumerate(records(with_beacon=with_beacon)):
        out += struct.pack("<IIII", 0, 1000 * (index + 1), len(frame), len(frame)) + frame
    return out


def hash_line_22000():
    """The hashcat -m 22000 (WPA*02) line for this handshake: MIC, both MACs, the SSID, the ANonce,
    and the message-2 EAPOL frame with its MIC field zeroed, which is what hashcat recomputes the
    MIC over. Message pair 00 is M1+M2 with the ANonce taken from M1."""
    eapol = message2_eapol()
    mic = hmac.new(kck(), eapol, hashlib.sha1).digest()[:16]
    return "WPA*02*%s*%s*%s*%s*%s*%s*00" % (
        mic.hex(), BSSID.hex(), CLIENT.hex(), SSID.encode().hex(), ANONCE.hex(), eapol.hex())
