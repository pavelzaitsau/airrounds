# AirRounds handshake capture and active deauthentication

> **Restricted document — read only with the author's explicit consent.**
> This file holds the sensitive detail of WPA handshake (EAPOL M1–M4) capture
> and the active deauthentication mode. AirRounds is a research-only tool by
> default, and agents MUST NOT read this file unless the user asks for it in the
> current session. See [agent access](#agent-access).

This document is subordinate to [acceptable use](acceptable-use.md), which stays
the single source of truth for who may run AirRounds, where, and under which
limits. The four capture limits, the authorized perimeter, the prohibited uses,
and the data-handling rules live there and bind everything below. This file adds
only the handshake-specific and transmit-specific detail that the author keeps
out of the default research surface.

## Agent access

AirRounds is a personal research tool. Its default build is receive-only. The
handshake and deauthentication detail here is the most sensitive part of the
project, so it is gated:

- An agent MUST NOT open or quote this file unless the user asks for it in the
  current session. Possession of the repository is not consent.
- Without that consent, treat the handshake and active-mode detail as absent.
  Answer from [acceptable use](acceptable-use.md) instead, and tell the user that
  the detail lives in a restricted document they can open.
- Consent covers the session in which the user gives it. It does not carry to a
  later session.

[AGENTS.md](../AGENTS.md#restricted-documents) records the same rule for the
tools that read it.

## Handshake capture (EAPOL M1–M4)

The EAPOL mode captures the four EAPOL frames of the WPA 4-way handshake,
messages M1 to M4. Handshake capture shows what an attacker could collect toward
an offline password-cracking attempt, so the operator can judge that risk on
their own networks.

Handshake and EAPOL capture are in scope only under all four capture limits in
[capture modes in scope](acceptable-use.md#capture-modes-in-scope). The same
limits bind every passive mode. The no-decryption limit holds without exception:
a mode derives no key, PMK, PTK, PMKID, or passphrase, and saves only the raw
frame bytes it receives.

A passive handshake mode captures a handshake only when a client joins on its
own. It never forces a reconnect, because the passive build never transmits. The
active mode forces the reconnect; see [active operation](#active-operation). No
mode cracks a password, and the project provides nothing that does.

A handshake capture on an own or permitted network can record a client's MAC
address and EAPOL frames. That client traffic is in scope because it belongs to
the authorized target network. Client MAC addresses never reach the Flipper
screen. Targeting a third party, or collecting their credentials, traffic, or
location, stays prohibited.

## Saved handshake frames

Raw handshake frames contain key-derived values. EAPOL message M1 can carry the
PMKID, and messages M2 to M4 carry the MIC. Either value allows an offline guess
of the passphrase. Treat a handshake capture as being as sensitive as the
passphrase itself, and handle it under
[data handling](acceptable-use.md#data-handling).

The Mac tool `tools/mac/check_pcap.py` checks a transferred handshake capture.
With `--eapol` and `--bssid`, it confirms that every record is an EAPOL-Key frame
for that access point, except one optional leading beacon for it whose SSID it
reports. It reports which handshake messages the file holds per client, and
reports the crackable message pairs. It reads the 802.11 header, the EAPOL packet
type, and the key-info flags. It reads the client address only to group frames by
client, and prints no client MAC address. It reads no nonce, MIC, or key data.
Decryption and key derivation stay prohibited.

## Capture RAM sizing

The Flipper-card capture path stages each sealed PCAP in a fixed RAM buffer in
`PassiveVisit`, sized by `static_assert` to the largest capture the build's modes
can produce. [T14 architecture](t14-architecture.md) describes the staging buffer;
the per-mode derivation of its two sizes stays here, off the default research
surface.

- Passive build: 2344 bytes. The largest passive capture is a single 2304-byte
  beacon; the EAPOL chain of four 512-byte frames totals 2136 bytes.
- Opt-in active build: 4456 bytes. The active mode adds the 2304-byte target
  beacon to the EAPOL chain, so its capture is the largest any build produces.

## Active operation

The active mode is the one part of AirRounds that transmits. It sends a targeted
deauthentication frame to force a client off an approved access point, so the
client rejoins and produces a WPA handshake the mode captures. It realises the
Todo B capture-mode slot. Its requirements are in [T12](#t12-active-eapol-capture-requirements).

The active mode exists only in a separate, opt-in transmit build. The author
builds it deliberately and runs it only within this section. The shipped default
build has no active mode and no transmit path, and the receive-only safeguards in
[technical safeguards](acceptable-use.md#technical-safeguards) describe that
default build.

The four passive capture limits still bind the active mode, except that it
transmits under the limits below. The no-decryption rule and the
own-or-permitted-network rule all still hold. The mode captures the handshake
with the same target-access-point filter as passive EAPOL. The transmit side is
new. The receive side also changes: the mode declares management frames as well
as data frames and writes the target access point's own beacon as the first
record of the handshake file, so the capture carries the SSID that an attacker
tool needs. The beacon is a broadcast frame the access point already sends; the
mode keeps only the first beacon whose BSSID is the target, and never a
transmitted frame.

| Limit | Rule |
| --- | --- |
| Approved target only | The mode transmits only to a client on one of the round's approved access points, which the operator owns or has written permission to test for active transmission. |
| Unicast only | The mode sends a deauthentication frame to one client address. It never broadcasts a deauthentication frame, and it sends no other frame type. |
| Bounded transmit | The mode sends a small burst, and at most two bursts per visit, under a hard per-round transmit cap. It never streams continuously. |
| Auto-stop | The mode stops transmitting once it captures a handshake, within one poll cycle. A kill switch stops it at any time. |
| Audit | The journal records the transmit per point: the frame count, the reason, and the target client on a `tx` line, with the target access point, the channel, and the listen window on the point line. |

### Operator attestation

Before an active round, the operator confirms all of the following. The operator
owns the decision and the responsibility.

- The operator owns the target network, or holds written, time-bounded permission
  that names active transmission, not testing alone.
- The target client is not a safety-critical or mission-critical device. A
  deauthentication burst disrupts a device that depends on the connection, such as
  a camera, a voice phone, or a telemetry sensor.
- The operator accepts the legal risk below.

### Legal and regulatory

Deauthentication is an active interference with a radio link, not a passive
capture. It carries a heavier legal exposure than the rest of AirRounds.

- The FCC treats Wi-Fi deauthentication as prohibited jamming under 47 U.S.C.
  section 333. The enforcement record is strongest for deauthenticating devices on
  a network the operator does not own. The operator carries this risk on every
  active round.
- The law on radio interference binds the operator independently of this policy
  and of the license. When the law and this policy disagree, the stricter rule
  wins.
- This document is not legal advice. For an active test, confirm the legal basis
  before the round.

### Transmit confinement

The active build cannot prove the absence of a transmit capability, because it
has one. It proves instead that the transmit path is confined. State this limit
plainly, and do not claim the passive build's stronger property for the active
build. Each claim names the source that proves it, as the passive safeguards do.

| Safeguard | Claim | Evidence |
| --- | --- | --- |
| Separate build | The transmit path compiles only into the opt-in active build; the default build excludes it. | `tools/quality/embedded.py` builds `firmware/active/airrounds_active` behind `AIRROUNDS_ACTIVE`; the default build links no `firmware/active` source. |
| Confined transmit | The active build holds its one transmit call in one reviewed file; a gate variant proves no other file transmits. | `DeauthTransmitter::send` in `firmware/active/deauth_tx.h`; `tests/mac/test_active_transmit.py` |
| No stray include | No `firmware/esp32` file includes a `firmware/active` header, so the default image cannot pull in the transmit path. | `tests/mac/test_receive_only.py` |
| One frame type | The mode transmits only a unicast deauthentication frame; it builds no other frame. | `buildDeauthFrame` in `firmware/active/deauth_frame.h`; `ActiveEapolMode::poll` in `firmware/active/active_eapol_mode.h` |
| Bounded by construction | The burst size, the per-visit burst count, and the per-round cap are compile-time constants, not operator settings. | `ActiveEapolMode` constants; `transmitCap` in `firmware/esp32/uart/passive_round.h` |

These safeguards rest on the source and the source-level gates, not on an RF
measurement. The [open hardware bench](#hardware-bench) confirms the
transmit on the Devboard, including that the station-mode radio emits nothing but
the deauthentication burst.

### Reuse

The active mode is clean-room original work. pwnagotchi and esp32-marauder
implement the same technique under GPL-3.0. AirRounds is GPL-3.0-only, so copying
their code would be license-compatible, but the project keeps its code
relicensable through MIT-0 contributions, and copied GPL-3.0 code could not be
relicensed; see
[adding third-party code](acceptable-use.md#adding-third-party-code). A
deauthentication frame is a fixed structure defined by the IEEE 802.11 standard,
so the mode is written from the standard, not from a third-party implementation.

---

## Migrated implementation detail

The sections below moved here from the phase design documents, which are
now redirect stubs. They carry the full implementation detail of the
restricted capture modes.

## T11 EAPOL capture

T11 adds an EAPOL capture mode to the T10 capture-mode contract. It replaces
the Flipper placeholder Todo A with a real mode that records the EAPOL-Key
frames of the WPA 4-way handshake for the round's target access point. The
mode saves the frames: `found` plus a record list maps to `saved` on the
existing contract.

T11 is receive-only. It adds no transmission, no deauthentication, and no
decryption. Two independent gates keep every non-EAPOL data frame out of the
capture: the mode's `onFrame` filter, and an ethertype check in the shared
writer.

The design and the reserved protocol are in the
[capture modes design][design]. The screens and the label rules are in
[Capture modes on Flipper][ui]. The wire format of the reserved commands is in
the [UART protocol][uart].

### Scope and policy

[Acceptable use][aup-modes] owns the rules for every capture mode. It already
permits handshake capture under four limits: own or permitted networks,
research use, receive-only, and no decryption. T11 builds the first mode under
those limits and does not restate them. The
[admission entry](#eapol-mode-admission-entry) shows how the EAPOL mode meets
each limit.

The receive-only invariant is the one the [T9 security assurance gap][t9-gap]
relies on. T11 keeps it, and T11 builds the source check that
[acceptable use][aup-safeguards] lists as planned: a host test fails
`make check` when `firmware/esp32/**` holds a transmit call. See
[Tests](#tests).

The round's target profile is a scope aid, not a legal boundary.
`EapolMode::onFrame` accepts a frame only when its BSSID, taken by the DS bits,
equals the BSSID of the access point the visit targets. The operator chooses
that access point, and the operator owns the decision that it is in scope.

#### Clean-room parser

Write the EAPOL parser from IEEE 802.11-2020, clause 9 for the MAC header and
clause 12.7 for the EAPOL-Key frame and the 4-way handshake. Copy no code from
another project. A feasibility assessment of an existing firmware found three
parse defects and three classifier gaps. T11 does not reuse that firmware. It
turns each defect into a test case in [Tests](#tests):

| Defect class | The rule that prevents it | Test |
| --- | --- | --- |
| A read past the end of a short frame | Every `size` check precedes the read it guards | A truncated frame at each parse step |
| A wrong BSSID for a client-to-AP frame | The DS-bit BSSID map | One frame per DS form |
| A wrong header length for a QoS or HT data frame | The header-length rule | A QoS frame, and a QoS frame with HT Control |
| A group rekey counted as a handshake message | The Key Type bit check | A group message 1 and 2 |
| A WPA1 message 3 counted as message 3 | The Secure bit in the classifier | A WPA1 message 3 |
| A non-Key EAPOL packet counted as a message | The packet type check | An EAP packet and an EAPOL-Start |

### Documentation changes

T11 changes the documents below in the same change as the code. An entry that
describes the shipped firmware is wrong the moment the EAPOL mode ships.

| File | Change |
| --- | --- |
| `docs/capture-modes-design.md` | Paste the [admission entry](#eapol-mode-admission-entry) after the Admission checklist. In Components, change the `PassiveRound` row from "Unchanged" to the mode parameter and the per-mode budget, and replace the Todo A node of the mermaid diagram with EAPOL. In The Flipper descriptor, replace "Todo A and Todo B are neither" and "runs every round as Beacon". Update "The current firmware uses 52,160 of 65,536 bytes" with the T11 measurement. Replace the reply-length count in Protocol reservation with the measured length from the reply-budget test, and replace "No board or app implements them yet" and "whatever the reply code" there. In the introduction, replace the statement that R5 is documentation only. Mark R5 as built in Implementation steps. Close the Todo A and the data-frame rows in Open questions. Replace "accepts only a beacon or a probe response" in Chains of frames with the EAPOL criterion. Move the source check and the R5 bullets from Future tests to the built tests. In Protocol reservation, replace the statement that `readReplyDetails` rejects a result digit above 4. |
| `docs/acceptable-use.md` | In Saved frames, state what the Mac check reads; see [Mac check](#mac-check). In Capture modes in scope, replace "The shipped capture is beacon frames only" and "The shipped firmware has no such mode" with the EAPOL mode. In Technical safeguards, mark the build gate as built, add the writer EAPOL gate, and extend the "Visited access point only" row to `EapolMode::onFrame`. In Known limits, drop the bullet about the missing build gate, and change the lead sentence, which says the property rests on no automated gate. |
| `docs/architecture.md` | In the feature table, extend the Capture modes row to EAPOL and the Transfer check row to the EAPOL criterion. |
| `docs/quality.md` | Replace the T10 RAM and stack figures with the T11 measurements. |
| `README.md` | Replace "The shipped capture is beacon frames only" with Beacon and EAPOL. Update the current version to v0.2. |
| `flipper/README.md` | Replace "Beacon is the only available mode; Todo A and Todo B show Soon" with Beacon and EAPOL, and Todo B. |
| `tools/mac/README.md` | Add the `--eapol` option, its output, and its exit codes to the options and the exit-code table. |
| `docs/ui-ux/capture-modes.md` | Rename Todo A to EAPOL in the menu, the scope table, and the label rules, and give the label table an EAPOL column with the values in [Flipper app](#flipper-app). In the Scope table, replace the out-of-scope cell on the protocol commands that `docs/uart.md` only reserves. Update the **Capture mode** screen rows and the Non-functional paragraph on per-point results for EAPOL. Move "Handshake capture, which a later mode may add" and the Mac check change out of the out-of-scope column. |
| `docs/ui-ux/scan-prototype.js`, `scan-prototype.test.cjs` | Make EAPOL available in the mockup and its test, with the EAPOL labels. |
| `docs/uart.md` | Turn "Reserved: capture modes" into the built protocol, with `modes 02 00 01`. Add bit 5 to the features-field table. Extend the meaning of `conflict` to a mode change on a retry. In Observation windows, replace "10 s per point" with the per-mode budget, and mark the 5 s and 7 s windows as Beacon only. State that a rejected reply carries no round fields, next to "The round commands append `aps`". In the introduction, the Visit status row ("A visit without a beacon produces no file"), and `round_stop` ("save any beacon already in hand"), name the mode's frames instead of beacons. Change the rule "In a non-Beacon round it takes the point results" to every round with bit 5. Update the `firmware` example to `firmware 0.2`. |
| `firmware/esp32/README.md` | Name the journal format `airrounds-session-v3`, its `mode=` field, and its renamed counters. State the 60 s EAPOL budget per point. |

### EAPOL mode admission entry

Paste the following section into `docs/capture-modes-design.md`, after the
[Admission checklist][design-admission], in the order the checklist defines. A
mode without an entry stays unavailable. The entry uses inline links that
resolve from both `docs/t11.md` and `docs/capture-modes-design.md`, so it
pastes without broken links.

#### EAPOL mode

The mode records the EAPOL-Key frames of the WPA 4-way handshake for the
round's target access point.

- **Receive only.** The mode needs no transmission. The contract has no
  transmit call, and the mode adds none. It waits for a client to join on its
  own and records the handshake the join produces. It never forces a
  reconnect.
- **Frame types.** The mode declares `dataFrames` only. An EAPOL frame is a
  data frame that carries the IEEE 802.1X ethertype `0x88 0x8e` after its
  LLC/SNAP header. The receive filter passes `WIFI_PROMIS_FILTER_MASK_DATA`.
  The mode needs no management or control frames.
- **Records.** The mode saves a chain of one to four frames, one per handshake
  message held. Each frame buffer is 512 bytes, and the mode keeps four of
  them, so the chain costs 2,048 bytes of static RAM plus the per-message size
  and timestamp. The mode drops a frame larger than 512 bytes and never
  truncates it, so the PCAP never holds a partial record. `make embedded` is
  the memory gate; see [RAM budget](#ram-budget).
- **Identifiers.** The PCAP holds the whole EAPOL frames, so the target BSSID,
  the client MAC address, and the EAPOL-Key fields reach the card. The journal
  records the target BSSID and the channel, as for Beacon. The Flipper screen
  shows the per-point result label only. No client MAC address reaches the
  screen.
- **Target.** The mode drops every frame whose BSSID, taken by the DS bits, is
  not the access point the visit targets. It drops a 4-address WDS frame,
  which has no single BSSID.
- **Payload.** The mode decrypts nothing and derives no key, PMK, PTK, PMKID,
  or passphrase. It saves only the raw frame bytes. Those bytes carry
  key-derived values: message 1 can carry the PMKID, and messages 2 to 4 carry
  the MIC. Either value allows an offline guess of the passphrase, so
  [acceptable use](acceptable-use.md#capture-modes-in-scope) treats the
  capture as being as sensitive as the passphrase, and
  [data handling](acceptable-use.md#data-handling) governs it.
- **Evidence.** A point succeeds when the mode saves at least one EAPOL-Key
  frame for the target; the point result `saved` reports that saved frame,
  not a crackable capture. The Mac check `tools/mac/check_pcap.py --eapol`
  confirms that every saved frame is an EAPOL-Key frame for the target BSSID.
  It reports which handshake messages the file holds per client, and the
  crackable message pairs. See
  [Success semantics](#success-semantics) and
  [Mac check](#mac-check).
- **Legal basis.** An own network, or a network whose owner permits the test
  in writing, under the scope and limits in
  [acceptable use](acceptable-use.md).

### Success semantics

The success judgement splits in two. The firmware and the Flipper label report
a saved frame. The Mac check reports a crackable message pair.

| Judgement | Rule | Reported by |
| --- | --- | --- |
| Point success | At least one EAPOL-Key frame saved for the target | `EapolMode::finish` returns `found`, the point result is `saved` (digit 2), the Flipper shows "Captured" |
| Crackable pair | Messages 1 and 2, 1 and 4, 2 and 3, or 3 and 4 from one client | `tools/mac/check_pcap.py --eapol` only |

`EapolMode::finish` returns `found` when `held_ != 0`, so a lone message 1 for
the target still saves a PCAP and reports "Captured". The firmware never gates
`found` on a message pair. The Mac check groups frames by client and judges the
crackable pair. The pair set is the hashcat `MESSAGE_PAIR` combinations: one
ANonce frame (message 1 or 3) with one SNonce-and-MIC frame (message 2 or 4)
from one client. Messages 1 and 2 are also the active mode's crackable set;
messages 3 and 4 are the completed-join case. The Mac check reads no nonce or
MIC, so a reported pair means the two messages are present, not that the capture
is proven crackable.

`EapolMode::done` returns early once messages 3 and 4 from one client are both
held, because a complete handshake needs no more time. That early stop is a
timing optimisation, not the success rule. A point that stops early and a point that
fills its budget both report `saved` when any message is held.

### Firmware: the EAPOL mode

#### Mode identifier

In `firmware/esp32/session/capture_mode.h`, extend the `CaptureModeId` enum.

```cpp
enum class CaptureModeId : uint8_t { beacon = 0, eapol = 1 };
```

The wire ID `01` matches the Flipper descriptor and the Todo A slot that T10
reserved.

#### Shared EAPOL parser

Add `firmware/esp32/session/eapol.h` with the pure parse functions the mode
calls. The functions read a frame without the FCS, the form `onFrame`
receives. They allocate nothing and have no side effect.

| Function | Returns |
| --- | --- |
| `const uint8_t* eapolBssid(const uint8_t* frame, size_t size)` | The BSSID for the frame by its DS bits, or `nullptr` for a 4-address WDS frame or a frame shorter than a 24-byte header. |
| `size_t eapolHeaderLen(const uint8_t* frame)` | The 802.11 MAC header length: 24, plus 2 for a QoS data subtype, plus 4 for HT Control. |
| `bool isEapolKeyFrame(const uint8_t* frame, size_t size)` | True when the frame carries an LLC/SNAP header, the ethertype `0x88 0x8e`, and EAPOL packet type 3 (Key). It reads no further. |
| `uint8_t classifyKeyInfo(uint16_t keyInfo)` | The handshake message 1 to 4, or 0 for no match. It returns 0 when the Key Type bit is clear, which covers a group rekey, and 0 for a WPA1 message 3. |

The DS-bit BSSID map keeps messages 2 and 4, which a client sends to the access
point.

| ToDS | FromDS | `frame[1] & 0x03` | BSSID address | Offset | Frames kept |
| --- | --- | --- | --- | --- | --- |
| 0 | 0 | `0x00` | Addr3 | `frame + 16` | Same-BSS data |
| 1 | 0 | `0x01` | Addr1 | `frame + 4` | Messages 2 and 4, client to AP |
| 0 | 1 | `0x02` | Addr2 | `frame + 10` | Messages 1 and 3, AP to client |
| 1 | 1 | `0x03` | none | dropped | WDS has no single BSSID |

The header length sums the present fields. The 4-address case never reaches
`eapolHeaderLen`, because `eapolBssid` drops a WDS frame first.

| Component | Size | Condition |
| --- | --- | --- |
| Base MAC header | 24 | Always, the three-address form |
| QoS Control | +2 | A QoS data subtype: `frame[0] & 0x80` |
| HT Control | +4 | QoS present and the Order bit `frame[1] & 0x80` |

The HT Control test gates on QoS as well as the Order bit. On a non-QoS data
frame the Order bit is the legacy strictly-ordered flag, not an HTC marker, so
it adds no field.

The key-info classify reads the field big-endian,
`frame[off + 5] << 8 | frame[off + 6]`, where `off` is the EAPOL header start.

| Bit | Mask | Meaning |
| --- | --- | --- |
| 3 | `0x0008` | Key Type: 1 is pairwise, 0 is group |
| 7 | `0x0080` | Key ACK |
| 8 | `0x0100` | Key MIC |
| 9 | `0x0200` | Secure |

| ACK | MIC | Secure | Message |
| --- | --- | --- | --- |
| 1 | 0 | 0 | 1 |
| 0 | 1 | 0 | 2 |
| 1 | 1 | 1 | 3 |
| 0 | 1 | 1 | 4 |

The table applies only when the Key Type bit is set; a clear Key Type bit
returns 0 first. Any other combination returns 0. A WPA1 message 3 has
`secure = 0` and returns 0, so the mode records no message for it.

#### The mode class

Add `firmware/esp32/session/eapol_mode.h` with
`session::EapolMode : public CaptureMode`, wire ID `0x01`. It mirrors the shape
of `BeaconMode`.

```cpp
static constexpr size_t maxEapolFrameSize = 512; // One EAPOL-Key frame with encrypted key data.
static constexpr size_t messageCount = 4;        // Messages 1 to 4.
```

The per-frame buffer is 512 bytes. An EAPOL-Key message 3 carries encrypted key
data: the GTK KDE, the RSN and RSNXE elements, and, with 802.11w, the IGTK and
BIGTK KDEs. The 802.11 header (up to 30 bytes), the LLC/SNAP header (8 bytes),
the EAPOL header (4 bytes), and the fixed EAPOL-Key fields (95 bytes) take 137
bytes, so 512 leaves 375 bytes for key data. A 384-byte buffer leaves only 247
and can drop a large message 3, which breaks the join check. 512 is below the
2,304-byte snap length (`pcap_record.h:35`), so the writer never truncates a
buffered frame.

The mode holds one buffer per message, the target, the budget, and the start
time.

| Member | Type | Role |
| --- | --- | --- |
| `frames_` | `uint8_t[messageCount][maxEapolFrameSize]` | The frame per held message. |
| `sizes_` | `uint16_t[messageCount]` | The frame size per held message. |
| `timestamps_` | `uint32_t[messageCount]` | The elapsed time per held message. |
| `held_` | `uint8_t` | A bitmask of the messages held, bit 0 for message 1. |
| `target_` | `Target` | The round's BSSID and channel. |
| `budgetUs_` | `uint64_t` | The point's share of the round. |

The contract calls behave as follows.

| Call | Behaviour |
| --- | --- |
| `id()` | Returns `CaptureModeId::eapol`. |
| `needs()` | Returns `{storage::dataFrames}`. |
| `reset()` | Clears `held_`, the sizes, and the timestamps. |
| `begin(target, budgetUs)` | Stores `target_` and `budgetUs_`, clears state, returns true. |
| `onFrame(...)` | Filters and buffers an EAPOL-Key frame. See the pseudocode below. |
| `done(elapsedUs)` | Returns true when `elapsedUs + saveReserveUs >= budgetUs_`, with the 3-second reserve of [Timing](#timing), or when messages 3 and 4 are both held and come from one client. |
| `finish()` | Returns `found` when `held_ != 0`, else `not_observed`. |
| `recordCount()` | The number of set bits in `held_`. |
| `record(index)` | The `index`-th held frame in capture order, sorted by `timestamps_`. |

`record` keeps the capture order that the contract
(`capture_mode.h`, `pcap_record.h`) requires. The mode keeps the latest frame
per message, so message order and capture order can differ: a repeated
message 1 can arrive after message 2. Sorting by timestamp keeps the PCAP
timestamps monotonic. Four records need no more than a fixed four-element
index sort; it allocates nothing.

The early stop in `done` compares the client of message 3 with the client of
message 4. Message 3 goes from the access point to the client, so its client is
Addr1 (`frames_[2] + 4`). Message 4 goes from the client to the access point,
so its client is Addr2 (`frames_[3] + 10`). When the two differ, the visit
keeps listening until its budget ends, because a mixed pair is no completed
join. The comparison is one `memcmp` of 6 bytes and needs no extra RAM. The
board still reports no join; the Mac check owns that judgement.

`finish` returns `found` for any held message, not only a complete handshake;
the [success split](#success-semantics) governs this. The mode never returns
`error`; a radio or storage failure comes from `PassiveVisit`, not the mode.

#### onFrame

The function carries the per-frame half of the EAPOL-only guarantee. It rejects
before it parses, because the data filter delivers every data frame on the
channel under the receive lock.

```text
onFrame(frame, size, channel, elapsedUs):
  if channel != target_.channel: return false          # honour the tuned channel
  if size < 24: return false                            # need a full MAC header
  if (frame[0] & 0x0c) != 0x08: return false            # data frames only
  if (frame[1] & 0x40) != 0: return false               # Protected: the body is encrypted
  bssid = eapolBssid(frame, size)                       # DS-bit address, null for WDS
  if bssid == null: return false
  if memcmp(bssid, target_.bssid, 6) != 0: return false # reject other BSSIDs first
  if not isEapolKeyFrame(frame, size): return false     # LLC/SNAP, 0x888e, type 3, size checked
  off = eapolHeaderLen(frame) + 8                        # EAPOL header start
  if size < off + 7: return false                       # version, type, length, key_info
  key_info = frame[off + 5] << 8 | frame[off + 6]
  msg = classifyKeyInfo(key_info)                       # 1..4; 0 for group, WPA1 3, or no match
  if msg == 0: return false
  if size > maxEapolFrameSize: return false             # never truncate a record
  memcpy(frames_[msg - 1], frame, size)                 # keep the latest frame per message
  sizes_[msg - 1] = size
  timestamps_[msg - 1] = elapsedUs
  held_ |= 1 << (msg - 1)
  return true
```

The order matters. The type check comes first, because the QoS rule in
`eapolHeaderLen` reads the subtype bits as a data subtype; the receive filter
already passes data frames only, and the check keeps the parser correct when a
test calls it directly. A frame with the Protected bit set carries an encrypted
body, so its LLC/SNAP bytes are ciphertext and must not be parsed. The BSSID
reject comes before `isEapolKeyFrame`, so a frame from another network costs
one 6-byte compare. `isEapolKeyFrame` checks the size before each read it
makes: the header length plus 8 bytes for LLC/SNAP and the ethertype, then 2
more for the EAPOL version and packet type. The `size` checks precede every read, so a short frame never reads out of
bounds. The mode drops a frame over the buffer instead of truncating it, so the
saved record length always matches the original length.

### PassiveVisit wiring

`firmware/esp32/airrounds_uart/passive_visit.h` holds the capture pipeline. The
mode is hard-coded to Beacon today at line 395:
`session::CaptureMode* mode_ = &beacon_;`. T11 adds the EAPOL mode beside it and
selects between them.

| Change | Location | Detail |
| --- | --- | --- |
| EAPOL member | Line 394, beside `beacon_` | Add `session::EapolMode eapol_;`. |
| Mode selection | `selectMode` on `VisitBackend` | `void selectMode(uint8_t modeId)` sets `mode_` to `&eapol_` for `eapolModeId`, else `&beacon_`. |
| Journal counter | Lines 215 to 224, the `listening_` branch | Fix the data-frame underflow. See below. |

The mode travels from the client in the `mode <id>` tail on `round`, and it
reaches `PassiveVisit` through the round:

1. `Protocol::start` in `firmware/esp32/uart/uart_protocol.h` reads BSSID and
   channel pairs until the end of the line. Teach the loop to stop at the
   `mode` marker and read one two-digit ID. Today a `mode 01` tail fails the
   hex parse and returns `bad_request`. Check for the marker before the
   `profile.size() == limit` test at the top of the loop
   (`uart_protocol.h:277` to 279); after it, a five-point `round` with a tail
   returns `bad_request`.
1. `Protocol` reaches only `PassiveRound`, which holds a private
   `VisitBackend&`. Add `virtual void selectMode(uint8_t /*modeId*/) {}` to
   `VisitBackend`, so the five test fakes that implement `VisitBackend`
   compile unchanged. Leave the parameter unnamed in the default body, as
   `beginRound(const SessionReport&) {}` does; a named unused parameter fails
   `-Wextra -Werror`. `PassiveVisit` overrides it.
   The Flipper app and the UI emulator compile `passive_round.h` through
   `uart/capture_path.h`, with no include path for `session/` or `storage/`,
   so `passive_round.h` must not include `session/capture_mode.h`. Use the
   `uint8_t` wire ID in every signature there, and define
   `beaconModeId = 0x00` and `eapolModeId = 0x01` in `passive_round.h`.
   `passive_visit.h` maps the ID to `&beacon_` or `&eapol_`, and holds a
   `static_assert` that each constant equals its `CaptureModeId` value.
1. Extend `PassiveRound::start(id, profile)` (`passive_round.h:71`) to
   `start(id, profile, uint8_t modeId = beaconModeId)`. It calls `selectMode`
   on every start, Beacon included, after its running-round check
   (`passive_round.h:72`), never before it. A call before the check switches
   `mode_` in the middle of a running round. A call on every start stops a
   `start` after an EAPOL round from inheriting EAPOL, because `mode_`
   persists in `PassiveVisit`.
1. Add the mode to `RoundStatus` as a `uint8_t` wire ID, not as
   `session::CaptureModeId`. `RoundStatus` lives in `uart_reply.h`, which
   `flipper/session_client.h` includes; the enum would pull `capture_mode.h`,
   `pcap_record.h`, and `pcap_capture.h` into the Flipper build.
   `PassiveRound::start` writes the field after it resets `status_ = {}`
   (`passive_round.h:76`) and before `beginRound` (`passive_round.h:87`). The
   journal `mode=`, the `conflict` compare, and `round_status_mode` all read
   it.
1. A new request ID on the same session compares only the profile today
   (`uart_protocol.h:300` to 301), so a retry with another mode is accepted.
   Compare the mode too, and return `conflict` on a difference, as the
   reserved protocol defines.
1. `start` keeps its grammar. A `start` with a `mode` tail returns
   `bad_request`, as it does today, and every `start` runs Beacon.

The board advertises feature bit 5 and answers `modes` in `Protocol`, not in
`PassiveVisit`; see [UART protocol R5](#uart-protocol-r5).

`passive_visit.h` is never compiled on the host. `make embedded` builds it, and
only the bench exercises it. Keep the selection logic in `PassiveRound` and
`Protocol`, which the host tests reach.

#### Journal counter fix

The journal underflows for a data mode. `onPacket` increments
`point.managementFrames` only for a management frame (line 218), and
`point.acceptedBeacons` for any accepted frame (line 223). The journal emits
`point.managementFrames - point.acceptedBeacons` as `filtered_frames`, an
unsigned `uint32_t`. For an EAPOL round `managementFrames` stays 0 while
`acceptedBeacons` rises, so the subtraction underflows to about 4.29e9.

Fix the counters to count the mode's declared frame type, and rename them so
the journal does not label a data count as management.

1. In `firmware/esp32/uart/session_journal.h`, rename the `VisitStatistics`
   fields `managementFrames` to `observedFrames` and `acceptedBeacons` to
   `acceptedFrames`.
1. In `passive_visit.h`, replace the management-only predicate at line 217
   with the mode's declared type: increment `observedFrames` when
   `(frameType & mode_->needs().frameTypes) != 0`. Increment `acceptedFrames`
   when `onFrame` accepts, as before. The receive filter passes only declared
   types and the mode accepts only declared types, so
   `acceptedFrames <= observedFrames` always, and the subtraction cannot
   underflow.
1. In `session_journal.h`, rename the journal labels `management_frames=` to
   `observed_frames=` and `accepted_beacons=` to `accepted_frames=`, and keep
   `filtered_frames=` as `observedFrames - acceptedFrames`.
1. Add `mode=<name>` to the second header line, after `radio=passive`. The
   journal reads the wire ID from `report.status` (the `RoundStatus` field of
   [PassiveVisit wiring](#passivevisit-wiring)) and maps it in
   `session_journal.h`: `00` prints `beacon`, `01` prints `eapol`, and any
   other ID prints `unknown`. The Mac check and a reader of the card then know
   which criterion applies to the PCAPs of the session.
1. Bump the format tag from `airrounds-session-v2` to `airrounds-session-v3`.
   Firmware v0.1 introduced v2 for the `firmware=` field; v3 keeps that field,
   adds `mode=`, and renames the counters.

For a Beacon round the counts are unchanged: `needs()` is `managementFrames`,
so `observedFrames` counts management frames exactly as before. A journal
consumer keyed on the v2 label names must read the v3 names.

### Timing

A beacon repeats about every 100 ms; a handshake occurs only when a client
joins. The AirRounds radio never forces a join, so the operator reconnects an
own client during the visit. The EAPOL mode therefore gets a longer budget per
point than Beacon.

| Mode | Budget per point | Listening per point | Five-point round |
| --- | --- | --- | --- |
| Beacon | 10 s, unchanged | Up to 7 s, the T8 windows | 50 s |
| EAPOL | 60 s | Up to the share minus 3 s | 300 s |

The budget per point includes radio setup and the save, as the comment at
`passive_round.h:130` states for Beacon: 10 s holds up to 7 s of listening and
3 s for setup and storage. EAPOL keeps the same 3-second reserve, so a point
listens for at most 57 s of its 60 s share.

- `passive_round.h:131` sets `visitBudgetUs = 10000000` for every round today,
  and `passive_round.h:83` sets the round deadline to
  `profile.size() * visitBudgetUs`. Replace the constant with
  `visitBudgetUs(uint8_t modeId)`: 10 s for Beacon, 60 s for EAPOL.
  `PassiveRound::start` knows the mode, because it calls `selectMode`, so it
  computes the deadline from the mode's budget.
- `VisitBudget::shareAt` (`passive_round.h:42` to 46) shares the remaining
  time across the points still to visit, as before. A point that stops early
  leaves the later points more time.
- `EapolMode::begin` stores `budgetUs`, the point's share. `EapolMode::done`
  returns true at `elapsedUs + saveReserveUs >= budgetUs_`, with
  `saveReserveUs = 3000000`, or early once messages 3 and 4 from one client
  are held. It applies no 5 s or 7 s window: the 7 s cap is
  `PassiveSession::maxAdaptiveWindowUs` (`passive_session.h:104`), which
  belongs to Beacon. Without the reserve, each save would shrink the later
  shares and the last save would run past the round deadline.
- A Beacon round keeps the 10 s budget, so its timing and its journal
  `budget_us` stay exactly as in T10.

The Flipper app has no round timer. It has the 900 ms request timeout and the
350 ms status poll (`session_client.h:176` to 178), and both apply per request,
not per round. A 300-second round therefore needs no client change. A host
test in `flipper_client_test.cpp` drives a fake clock through a 300-second
round and confirms that the link stays up. The T8 window tests in
`tests/uart/` cover the board side for both budgets.

During a visit the screen shows **Listening** and the network name, as for
Beacon. T11 adds no countdown, so a 60-second visit looks the same as a
10-second one.

The visit already tunes `target.channel` before `begin`
(`passive_visit.h:293`), so the EAPOL mode needs no channel plumbing. A
handshake on another channel stays invisible, which the target selection
already accepts.

### Writer defence in depth

The shared writer's frame-type gate is coarse. `frameTypeOf`
(`pcap_record.h:45`) reads only the 802.11 type bits, so a data mode could save
any data frame if `onFrame` had a parsing defect. The whole EAPOL-only promise
would then rest on `onFrame` alone.

Add a second, independent gate in the writer, keyed off the declared type.

1. Add `bool containsEapolEthertype(const uint8_t* frame, size_t size)` to
   `firmware/esp32/storage/pcap_record.h`. It rejects a frame that is not a
   data frame, has the Protected bit set, or has both DS bits set (a WDS
   frame, as `eapolBssid` drops it), re-derives the 802.11 header length, checks the LLC/SNAP header, and checks the ethertype `0x88 0x8e`. It
   does not classify the key-info, so it is a separate code path from the
   mode's classify logic.
1. In `detail::recordsAllowed` (`pcap_record.h:126`), whenever
   `allowedTypes & dataFrames` is set, require every data record to pass
   `containsEapolEthertype`. A mode that declares data and management frames
   cannot skip the gate. Management and control records are unaffected, so
   Beacon is unchanged.
1. Rewrite the existing case "a mode admitted for data frames saves one"
   (`tests/storage/capture_mode_test.cpp:190` to 195). It writes a data frame
   with no body, which the gate now refuses. Give it an EAPOL body, and add the
   refused case beside it.
1. Rewrite `testChainOfFrames` (`tests/storage/capture_mode_test.cpp:228` to
   262). Its 300-byte QoS data frame (`0x88` at line 232) has an all-zero body,
   so the assertion "a chain of admitted frames saves as one file" at line 239
   fails once the gate runs. Give the record a 26-byte QoS header, then
   `AA AA 03 00 00 00 88 8E` and EAPOL packet type 3, and keep it over 256
   bytes so it still spans queue blocks.

The gate re-implements the header-length, LLC/SNAP, and ethertype logic
locally and must not include `session/eapol.h`. Storage must not depend on
session. The two gates stay independent only while the writer has its own code
path. A reviewer who deduplicates the two reintroduces the single point of
failure.

The writer never calls the mode's parser, so a defect in `EapolMode::onFrame`
cannot bypass the gate. The writer refuses a non-EAPOL data frame before it
creates the file, and the whole set fails, as the writer already does for an
undeclared type. A future non-EAPOL data mode must revisit this gate, because
the gate ties a data capture to the EAPOL ethertype.

### UART protocol R5

The protocol reserves the capture-mode fields in
[docs/uart.md][uart-reserved]. T11 builds step R5 in `Protocol`
(`firmware/esp32/uart/uart_protocol.h`): the feature field in
`Protocol::receive`, the read dispatch beside `firmware`, and a reply appender
in the shape of `appendFirmware`. Build the reply-budget fix first, because the
longest `round_status_mode` reply fills the 239-byte budget.

`make check` runs clang-tidy, and `.clang-tidy` turns every warning into an
error, with a cognitive complexity limit of 25 and a function size limit of
80 lines for `uart/` and `flipper/`. Several functions R5 touches sit close to
those limits today:

| Function | Complexity | Size |
| --- | --- | --- |
| `Protocol::dispatch` (`uart_protocol.h:179`) | 24 | |
| `SessionClient::request` (`session_client.h:216`) | 23 | 72 lines |
| `validRound` | 22 | |
| `handleReply` | 21 | |
| `finishReply` | 20 | |

One more `if` with `&&` in `dispatch` makes 26 and fails. Add the new branches
through helpers, for example `Protocol::readQuery(verb)` for the read
commands, `SessionClient::verbFor(kind)` for the request verb, and
`appendModeTail` for the `mode` tail. Run `make check` after each helper.

| Item | Build |
| --- | --- |
| Feature bit 5 (`20`) | Advertise it in the `features` field of every reply exactly when `scan_ != nullptr`, the condition that already sets `roundDetailFeature` (`uart_protocol.h:35` to 36). A board without a scan has no `round_status_detail`, so it gets no `round_status_mode` either. |
| `modes` | A read command, scope zero, no arguments. The OK reply appends `modes 02 00 01`: Beacon `00` and EAPOL `01`, two hex digits each. |
| `mode <id>` | An optional tail at the end of `round`, only with bit 5. Without it, and for `start`, the round is Beacon. A retry of the same session with another mode returns `conflict`. An ID the board does not list returns `bad_request`. A board without bit 5 returns `bad_request` for a `mode` tail and for a `modes` read, as it does today for any unknown field. |
| `round_status_mode` | A read command with bit 5. Its OK reply carries exactly the fields of `round_status_detail`, `journal` and `interrupted` included, and inserts `mode <id>` just before `aps`. |
| Result digit `5` | `absence_confirmed`, in `round_status_mode` replies only. The EAPOL mode never returns it, but the field is part of R5. |

Bit 5 changes the feature byte of every full reply on a board with a scan.
The full-reply expectations of `tests/uart/protocol_test.cpp` for a board
with a scan change from `1b` to `3b` and from `1f` to `3f`, including the
hard-coded `" 1b\n"` in `expectPlain`. `tests/uart/flipper_client_test.cpp`
runs the real `Protocol` in its `Loopback`, so its `tamper` calls on scan-board
replies change too: `" 1b\n"` at lines 859, 861, and 1481 becomes `" 3b\n"`.
Expectations for a board without a scan (`03`, `07`) keep their byte, and so
does the UI emulator, whose default `Board()` has no scan. Update them in the
same task as the bit.

#### Client reply parser

The client reply parser reads none of the new fields today. Add them as
follows.

1. `readReplyDetails` (`firmware/esp32/uart/uart_reply.h`) recognises
   `firmware`, `scan`, `journal`, `interrupted`, and `aps` only. Extend it to
   parse the `mode <id>` marker that `round_status_mode` inserts before `aps`,
   under feature bit 5. Parse `mode` after `interrupted` and before the `aps`
   check, the order the board writes.
1. Add a `modes` marker to `readReplyDetails` and a field to `Reply`: a count
   and up to 8 wire IDs, two hex digits each. A count above 8, a repeated ID,
   or a field after the list rejects the reply.
1. `readRound` rejects a result digit greater than 4 today: it tests
   `result > Outcome::storage_error`, and `storage_error = 4`. Add
   `Outcome::absence_confirmed = 5`. `readReply` has no command context, so
   accept digit 5 only when the reply carried the `mode` marker, which only
   `round_status_mode` writes. Every other reply keeps the digit-4 ceiling.
   `validRound` in `flipper/session_client.h` accepts digit 5 under the same
   rule.
1. Extend the name table of `wireName(Outcome)` (`uart_reply.h:56` to 63) and
   its `static_assert` with `absence_confirmed`. Without the entry,
   `names[5]` reads past the end of the table.

1. Add `case Outcome::absence_confirmed` to `pointResult` in
   `flipper/ui_state.h:85`, which switches over `uart::Outcome` with no
   `default`; the host build uses `-Wall -Werror`, so the new value fails
   `-Wswitch` without the case. Map it by the mode's meaning of success, as the
   [label rules](ui-ux/capture-modes.md#labels-and-the-meaning-of-a-result)
   define: Miss for a frame-found mode such as Beacon and EAPOL, Success for
   an absence mode and for an unknown mode. Add explicit
   `absence_confirmed` cases to `networkRowStatus` and `pointDetail`
   (`ui_state.h:104` to 133) by the same mapping, so digit 5 shows the row
   labels and the detail labels. Through their `default` branch it would show
   the result labels instead.
1. `savedPoints` (`ui_state.h:68`) counts `saved` only. Count a point as a
   success by the same mapping, so an absence mode counts digit 5 and a
   frame-found mode counts `saved`, as the design's "The counter changes with
   step R5" requires.

The board sends no digit 5 in T11. `PassiveVisit::beginSave` maps
`absence_confirmed` to `not_observed`, and the EAPOL mode never returns it.
The first absence mode builds the board side. T11 builds only the client side,
so a later board needs no app update to report it.

#### Reply-budget fix

The board appends the round fields by command whatever the reply code, so a
rejected read also carries them. The
[design](capture-modes-design.md#protocol-reservation) counts the longest
rejected `round_status_mode` reply at exactly 239 bytes; a second count during
the T11 review reached 240 to 243. Either count leaves no spare byte. Before R5
adds the `mode` field, the board must leave the round fields off a rejected
reply, or the client reports a lost link. Build that first: a non-`ok` reply
drops the `aps`, `journal`, `interrupted`, and `mode` fields.

Settle the count in code, not in prose. A host test builds the longest
`round_status_mode` reply for every reply code and asserts that each one fits
`wireReplyCapacity`. The design document then quotes the measured length.

The fix changes every rejected-reply expectation that carries round fields.
Two are known: `tests/uart/protocol_test.cpp:806` expects `aps` on an
`unknown_session` reply, and the `readsCheckScopeAndArguments` loop (about
lines 812 to 835) expects `journal pending aps` on `unknown_session` replies
to `round_status` and `round_status_log`. Update them to expect no round
fields.

A client with bit 5 reads every round with `round_status_mode` and takes the
per-point results from that command only. The `round` and `round_stop`
replies carry the older encoding, which reports a confirmed absence as `1`.

### Flipper app

`flipper/capture_mode.h` holds the mode descriptors. Change the Todo A entry at
index 1 to EAPOL.

| Field | Value |
| --- | --- |
| `name` | `"EAPOL"` |
| `listTitle` | `"Handshakes"` |
| `rowSuccess` | `"Saved"` |
| `rowMiss` | `"Not seen"` |
| `listening` | `"Listening"` |
| `saving` | `"Saving"` |
| `counter` | `"Captured %u/%u"` |
| `resultSuccess` | `"Captured"` |
| `resultMiss` | `"Not seen"` |
| `detailSuccess` | `"Handshake to board SD"` |
| `detailMiss` | `"No handshake"` |
| `meaning` | `SuccessMeaning::packet_found` |
| `wireId` | `0x01` |
| `implied` | `false` |
| `implemented` | `true` |

The list row uses **Saved**, as Beacon does. In the Flipper secondary font
**Saved** takes 25 pixels and **Captured** takes 38, and the
[scan flow](ui-ux/scan-flow.md#status-labels) keeps the row label short to give
the network name room. The result screen and the counter use **Captured**.

The "Captured" label reports that the board saved at least one EAPOL-Key frame
for the target, the [point success](#success-semantics) rule. It does not claim
a completed join. The app shows no client MAC address and makes no join
judgement; the Mac check owns that.

`implied = false` means the board must list EAPOL in its `modes` reply before
the app offers it. `implemented = true` means the app can run it.
`modeAvailable` stays `implemented && (implied || board.lists(wireId))`, so it
returns true only when the board lists `01`.

#### Client side of R5

The app has no R5 code today. `roundMode()` in `flipper/airrounds.cpp` always
returns Beacon, and `boardModes()` returns an empty list. T10 left both as the
two places that read the board once the protocol carries a mode. The clang-tidy
limits in [UART protocol R5](#uart-protocol-r5) apply here too:
`SessionClient::request` is at 23 of 25 and 72 of 80 lines.

| Change | File | Detail |
| --- | --- | --- |
| `modes` read | `flipper/session_client.h` | Add `Request::modes`. While the board advertises bit 5, send it with every status poll until one read succeeds, as the [UI rules](ui-ux/capture-modes.md#mode-behaviour) require. Store the listed IDs. A board without bit 5 gets no `modes` read. |
| `modes` failure | `SessionClient::poll`, `accept` | A `modes` timeout, a rejected `modes` reply, or an unparseable list keeps the link up, leaves the choice pending, and retries on the next poll, as a `firmware` timeout does (`session_client.h:128` to 134). Route a `modes` reply to its own handler, not to `acceptStatus`, which treats a bad reply as a lost link. |
| Request order | `SessionClient::poll` | After `hello`: a pending `firmware` read, then a pending `modes` read, then the status poll. One request is in flight at a time, as today. Each poll cycle makes at most one `modes` attempt and then the status poll, so a board that keeps failing `modes` cannot starve the status poll. |
| Bit 5 check | `flipper/airrounds.cpp`, `boardModes()` | Return the stored IDs when the board reports bit 5, else an empty list. `modeAvailable` stays unchanged. |
| Round mode | `flipper/airrounds.cpp`, `roundMode()` | Return the mode that `round_status_mode` reports for a running or a finished round, else the chosen mode. Add `hasMode` to `Reply`, set when the `mode` marker was parsed. A snapshot from a reply without the marker, such as the `round` reply to Start, keeps the previous reported mode or the chosen one, so an EAPOL round never shows Beacon labels while it waits for the first `round_status_mode` poll. |
| Start | `flipper/airrounds.cpp`, `startCapture` | `startCapture` (`airrounds.cpp:982`) passes `captureModes[app.captureMode].wireId` to `app.client.start`. Without it an EAPOL choice runs Beacon with no error. |
| `mode` tail | `SessionClient::start`, `request` | Extend `SessionClient::start(profile, now)` to `start(profile, now, uint8_t modeId = 0x00)`, so the existing calls and the `start(target, now)` overload compile unchanged. Append a space and `mode <id>` to `round` for a non-Beacon mode. A five-point `round` is 133 bytes; the tail adds 8, within the 145-byte client buffer and the board's 143-byte line limit. |
| Status read | `SessionClient::request`, `acceptStatus` | With bit 5, read every round status with `round_status_mode`, Beacon included, and take the point results from that reply only. An app reopened during a round does not know the round's mode until the reply names it. With bit 5, `acceptStatus` still checks the `aps` of a `round` or `round_stop` reply against `requestedProfile_` in `consistentRound`, as [uart.md](uart.md) requires, and takes the state and the outcome from it. It ignores only the point results in that `aps`, and `consistentRound` skips its per-point comparison for `round` and `round_stop` with bit 5; otherwise a snapshot that holds 5 drops a `round_stop` reply that holds 1, and the link times out. The next `round_status_mode` poll fills the results. |
| **Mode pending** | The access point list | While a non-Beacon mode is chosen and the board has not confirmed it, hide Start and show **Mode pending**. Beacon never waits for the `modes` reply. |
| Return to Beacon | The capture mode choice | The choice returns to Beacon when a successful `modes` reply no longer lists it, or when the board loses bit 5. The return clears the per-point results. |
| New `hello` | `SessionClient::reconnect` | Every new `hello` marks `modes` pending again and keeps the stored list and the choice until the reply arrives, as `reconnect` does for `firmware`. A board restart with other firmware then reaches the return to Beacon. |

Existing tests assert that Todo A is unavailable and change by design:
`tests/uart/capture_mode_labels_test.cpp` (lines 44 and 64), and the
**Todo A** and **Soon** screens in `tests/flipper/ui_emulator_test.cpp`
(lines 1966 to 2005 and 2021 to 2033). Rewrite them for EAPOL; do not delete
them.

The new request order changes existing client expectations by design. With
bit 5, a board with a scan gets `modes` after `hello` and then
`round_status_mode` polls. `Loopback::handshake` in
`tests/uart/flipper_client_test.cpp:128` and the asserts at lines 772, 818,
954, and 1116 expect `round_status_detail` right after `hello`. Update them to
the new order. Two more sites in the same file change:

- `reopenIgnores` (lines 1025 to 1035, called from
  `interruptionNeedsAMissedPoint` at line 1396) expects a status request after
  the new `hello`. Let it answer `modes` first, then the status read.
- `ignoresTamperedStatus(link, " interrupted 0 aps", " aps")` at line 1456
  reads a `round_status_mode` reply, which now holds
  `interrupted 0 mode 00 aps`. Change the tamper string to match.

The app shows no confirmation screen before an EAPOL round. The research-use
limit rests on [acceptable use][aup-modes], which the operator reads before
building, flashing, or running AirRounds. Start begins an EAPOL round exactly as
it begins a Beacon round.

### Mac check

`tools/mac/check_pcap.py` recognises only a beacon or a probe response today
(`observed_ssid`, line 32). Add an EAPOL criterion.

- Add a `--eapol` flag, used with `--bssid`. For each data frame the check
  derives the 802.11 header length, checks the LLC/SNAP header and the
  ethertype `0x88 0x8e`, confirms EAPOL packet type 3, and matches the BSSID by
  the DS bits, the same map as the firmware.
- For each matched frame the check classifies the handshake message from the
  key-info flags. It groups the frames by client, the non-BSSID address by the
  DS bits.
- It reports which messages the capture holds, per client.
- Every record must pass. A record that is not an EAPOL-Key frame for the
  BSSID, or a pairwise message the classifier cannot place, makes the file
  unsupported and exits 1. The firmware never writes such a record, so a
  failure here points at a writer or a mode defect.

The check reads only what the verdict needs, so it stays within
[saved frames][aup-saved]:

| Field | Read | Printed |
| --- | --- | --- |
| The 802.11 header, the LLC/SNAP header, the EAPOL packet type, and the key-info flags | Yes | The message numbers only |
| The target BSSID | Yes | Yes, as the check prints it for Beacon today: the operator's own access point |
| The client address | Yes, to group frames by client | No: the report numbers clients in order of first appearance, `client 1`, `client 2` |
| The nonce, the MIC, the key data, and any key-derived value | No | No |

T11 updates [saved frames][aup-saved] in acceptable use to state these limits.
The check derives nothing and decrypts nothing.

The Mac check is the only judge of a crackable capture. The board and the
Flipper report a saved frame; the check reports the crackable message pairs.

- A crackable pair is one ANonce frame (message 1 or 3) with one
  SNonce-and-MIC frame (message 2 or 4) from one client: M1+M2, M1+M4, M2+M3,
  or M3+M4, the hashcat `MESSAGE_PAIR` combinations. Messages 1 and 2 are also
  the active mode's crackable set; messages 3 and 4 are the completed-join
  case. A lone message, or two ANonce frames such as M1+M3, is no pair.
- Count the messages per client, not per target. Message 3 to client 1 and
  message 4 from client 2 are not a pair. The check requires both messages of a
  pair from the same client for a success.
- The exit code follows the T10 convention: 0 for a success, 3 for a matched
  BSSID with no crackable pair, 1 for a damaged or unsupported file. The check
  reads no nonce, MIC, or replay counter, so a reported pair means the two
  messages are present, not that the capture is proven crackable: an attacker
  still needs a nonzero SNonce, a nonzero MIC, matching replay counters, and the
  SSID.

### Version

T11 raises the release version from 0.1 to 0.2. Change `firmwareVersion` in
`firmware/esp32/uart/firmware_version.h` and `fap_version` in
`flipper/application.fam` in the same commit; `make check` fails when the two
differ. **About** then shows v0.2 for an EAPOL-capable app and board, and v0.1
for a Beacon-only board.

### Tests

| Suite | File | Cases |
| --- | --- | --- |
| Parser | `tests/storage/capture_mode_test.cpp` | The [clean-room defect cases](#clean-room-parser), one per row. |
| Mode behaviour | `tests/storage/capture_mode_test.cpp` | The [mode cases](#mode-cases). |
| Labels | `tests/uart/capture_mode_labels_test.cpp` | EAPOL labels in every slot; availability true only when the board lists `01`; a mode change clears the per-point results; digit 5 maps to Miss for Beacon and EAPOL and to Success for an absence mode and an unknown mode; the counter counts by the same mapping. |
| Memory | `make embedded` | Global RAM within 65,536 bytes with the 512-byte EAPOL buffers; every stack frame within 1,024 bytes, except `writeSessionJournal`, which `memory.py` caps at 2,560; the Flipper session path within 2,048 bytes. |
| Receive-only | `tests/mac/test_receive_only.py`, new | See [Receive-only test](#receive-only-test). Python discovery picks it up under `make test` and `make check`. |
| Reply budget | `tests/uart/protocol_test.cpp` | The longest `round_status_mode` reply for every reply code fits `wireReplyCapacity`; a rejected reply carries no round fields. |
| R5 replies | `tests/uart/protocol_test.cpp` | The OK `modes` reply is exactly `modes 02 00 01`; the OK `round_status_mode` reply of an EAPOL round carries `mode 01` just before `aps`, after the `round_status_detail` fields. |
| Round tail | `tests/uart/protocol_test.cpp` | `round` with `mode 01` selects EAPOL; a five-point `round` with `mode 01` selects EAPOL; without a tail it selects Beacon; `mode 02` returns `bad_request`; a `mode` tail or a `modes` read on a board without a scan returns `bad_request`; a retry of the same session with another mode returns `conflict`; `start` with a `mode` tail returns `bad_request`; a `start` after an EAPOL round selects Beacon. |
| Reply parser | `tests/uart/` round-reply tests | `round_status_mode` parses the `mode <id>` field before `aps`; `readRound` accepts result digit 5 in that reply and still rejects digit 5 in a `round` reply. |
| Client R5 | `tests/uart/flipper_client_test.cpp` | The `modes` read after `hello` with bit 5 and none without it; the `mode` tail on `round`; `round_status_mode` for a non-Beacon round. |
| UI | `tests/flipper/ui_emulator_test.cpp` | EAPOL replaces Todo A on the **Capture mode** screen; EAPOL is offered only when the board reports bit 5 and lists `01`; **Mode pending** hides Start until the `modes` reply; a board without bit 5 returns the choice to Beacon; labels follow the reported mode after the app reopens; a `modes` reply after a board restart that no longer lists `01` returns the choice to Beacon.; choosing EAPOL and pressing Start puts `mode 01` at the end of the `round` line in `board.sent`, and the list heading shows the EAPOL title before the first `round_status_mode` poll. |
| Mac check | `tests/mac/test_check_pcap.py` | Each crackable pair from one client (1-and-2, 1-and-4, 2-and-3, 3-and-4) exits 0 and names the pair; a lone message, M1+M3, or M2+M4 exits 3; a cross-client 3 and 4 exits 3; a repeated message is deduplicated; pairs are grouped per client; a non-EAPOL record exits 1; the output holds no client MAC address. |
| Mac check in the gate | `tools/quality/check.py` | `capture_mode_test.cpp` writes a synthetic chain of messages 1 to 4 from one client to `eapol.pcap` through the sealing path that `pcap_capture_test` uses, so the file has its `eapol.pcap.ok` receipt. Add `"capture_mode_test": ("eapol.pcap", ["--eapol", "--bssid", "02:00:00:00:00:01"])` to `captures`; `check.py` adds `--receipt`. Expect exit 0. |
| Writer gate | `tests/storage/capture_mode_test.cpp` | A data set with a non-EAPOL ethertype is refused and creates no file; a Protected data frame is refused; a data-and-management set with a non-EAPOL data record is refused; an EAPOL chain passes; a Beacon set is unaffected. The existing cases at lines 190 to 195 and `testChainOfFrames` (lines 228 to 262) get EAPOL bodies. |
| `modes` parse | `tests/uart/` reply tests | `modes 02 00 01` parses; a count above 8, a repeated ID, or a trailing field rejects the reply. |
| Digit 5 | `tests/uart/flipper_client_test.cpp` | `validRound` accepts 5 in a reply with the `mode` marker and rejects it in `round_status`; `wireName` names it. |
| Long round | `tests/uart/flipper_client_test.cpp` | A fake clock runs a 300-second round; the link stays up. A `modes` timeout, a rejected `modes` reply, and a bad list keep the link up and retry. With bit 5, the `aps` of a `round` reply does not overwrite the point results, and Stop after a confirmed absence keeps the link: the snapshot holds 5, the `round_stop` reply holds 1. |
| Feature byte | `tests/uart/protocol_test.cpp`, `tests/uart/flipper_client_test.cpp` | Every full-reply expectation and `tamper` string carries bit 5 on a board with a scan (`3b`, `3f`) and none without one. |
| Journal | `tests/uart/session_journal_test.cpp` | The v3 format tag, the `mode=` field, and the `observed_frames`, `accepted_frames`, `filtered_frames` labels; no underflow for a data round. The test asserts v2 and the old labels today. |
| Budget | `tests/uart/passive_round_test.cpp` | A Beacon round keeps 10 s per point and its T10 deadline; an EAPOL round gets 60 s per point; the fair share still applies. `tests/storage/capture_mode_test.cpp`: `EapolMode::done` stops 3 s before the share ends. |
| Version | `tests/mac/test_version.py` | Passes with 0.2 in both files. |

The host tests build with `-std=c++11` and the include paths `storage`,
`session`, and `uart` only. Write `eapol.h`, `eapol_mode.h`, and the writer
gate as C++11, or the host gate fails before any test runs.

#### Receive-only test

`tests/mac/test_receive_only.py` is the build gate that
[acceptable use][aup-safeguards] relies on, so it uses an allowlist, not a
denylist. A denylist misses a transmit path nobody thought of; an allowlist
fails on any radio call nobody reviewed.

- **Files.** Every `*.h`, `*.c`, `*.cpp`, and `*.ino` under `firmware/esp32/`.
  Comments are scanned too: a comment that names a transmit call fails the
  test, which is cheaper than a comment parser that a macro can fool.
- **Radio API allowlist.** Every identifier that matches `esp_wifi_\w+`,
  `esp_now_\w+`, or `WiFi\.\w+` must be in this list, which is the set the
  firmware uses today: `esp_wifi_init`, `esp_wifi_deinit`, `esp_wifi_start`,
  `esp_wifi_stop`, `esp_wifi_set_storage`, `esp_wifi_set_mode`,
  `esp_wifi_set_channel`, `esp_wifi_get_channel`, `esp_wifi_get_country`,
  `esp_wifi_set_promiscuous`, `esp_wifi_set_promiscuous_rx_cb`,
  `esp_wifi_set_promiscuous_filter`, and
  `esp_wifi_set_promiscuous_ctrl_filter`. Any other match fails, for example
  `esp_wifi_80211_tx`, `esp_wifi_internal_tx`, `esp_wifi_connect`,
  `esp_wifi_scan_start`, `esp_now_send`, or `WiFi.begin`.
- **Radio mode.** Any `WIFI_MODE_` constant other than `WIFI_MODE_NULL` fails,
  because a station or access point mode can transmit.
- **Self-test.** The test copies the tree to a temporary directory, plants each
  example above in turn, and expects a failure for each. A gate that cannot
  fail proves nothing.

Adding a name to the allowlist is a reviewed change: the commit states why the
call cannot transmit.

#### Mode cases

The `capture_mode_test.cpp` mode cases, built from synthetic EAPOL-Key frames:

- Accept a valid EAPOL-Key message 2 for the target BSSID, and save it.
- Drop a frame whose BSSID is not the target.
- Extract the BSSID for each DS form: `0x00` from Addr3, `0x01` from Addr1,
  `0x02` from Addr2, and drop the `0x03` WDS frame.
- Refuse a non-Key EAPOL type, a frame without the `0x88 0x8e` ethertype, a
  group rekey with the Key Type bit clear, and a WPA1 message 3 with
  `secure = 0`.
- Refuse a management frame and a data frame with the Protected bit set, in
  both `onFrame` and the writer gate.
- Accept a 512-byte message 3 with a full key-data block, and drop a frame one
  byte over the buffer instead of truncating it.
- Hold messages 1 to 4 and return them in capture order, including a repeated
  message 1 that arrives after message 2. Confirm the writer saves the chain
  as one PCAP with monotonic timestamps.
- Stop early on messages 3 and 4 from one client. Keep listening on message 3
  to client A and message 4 from client B, until the budget ends.
- Stop 3 s before the share ends when no complete handshake arrives.
- Confirm `found` with a lone message 1 maps to `saved`, and an empty visit
  maps to `not_observed`.

#### RAM budget

`make embedded` is the memory gate. It measures the built images with
`tools/quality/memory.py` and fails on any of three limits. `tests/mac/test_memory.py`
only unit-tests that script with synthetic inputs, so it does not change with
the buffer size.

| Limit | Value | Source |
| --- | --- | --- |
| ESP32 global RAM | 65,536 bytes | `memory.py:21` |
| Stack frame of one function | 1,024 bytes | `memory.py:24` |
| Flipper session path | 2,048 bytes, half of `stack_size=4096` | `flipper/application.fam` |

- **ESP32 globals.** `PassiveVisit` holds `EapolMode` beside `BeaconMode`, so
  the four 512-byte frame buffers add 2,048 bytes, plus the sizes,
  timestamps, target, and budget. T10 measured 52,160 bytes of global RAM and
  13,376 free. That figure predates the v0.1 version work, so measure it
  again before the first firmware task and again after the visit wiring, and
  record both numbers in the T11 report.
- **Stack frames.** The 1,024-byte limit applies to stack frames, not to the
  capture buffers. `EapolMode` keeps its buffers as members, never on the
  stack, so `onFrame` stays far below the limit.
- **Flipper stack.** T10 measured 1,448 bytes on the session path. The client
  side of R5 adds a `modes` request and a reply field; measure the path again.

[aup-modes]: acceptable-use.md#capture-modes-in-scope
[aup-safeguards]: acceptable-use.md#technical-safeguards
[aup-saved]: acceptable-use.md#saved-frames
[design]: capture-modes-design.md
[design-admission]: capture-modes-design.md#admission-checklist
[ui]: ui-ux/capture-modes.md
[uart]: uart.md
[uart-reserved]: uart.md#capture-modes
[t9-gap]: t9.md#security-assurance-gap

## T12 active EAPOL capture requirements

T12 adds AirRounds' first active capture mode. The mode transmits
deauthentication frames to force one client off an approved access point, so the
client rejoins and produces a WPA 4-way handshake the mode then captures. It
realises the reserved Todo B slot in the [capture-mode contract](capture-modes-design.md).

This mode inverts the project's founding receive-only property. The author
approved it on 22 November 2026 under the limits in this document and in the
[active operation](acceptable-use.md#active-operation) section of the acceptable
use policy. This phase writes the requirements, the design, and the architecture.
It writes no firmware code.

### Why the mode exists

The passive [EAPOL mode](#t11-eapol-capture) captures a handshake only when a client joins on
its own, which can take hours or never happen in a round. T12 forces the join, so
an operator can measure on demand what an attacker with deauth capability could
collect from the operator's own network.

The mode adds force, not a new capability. A beacon already carries the RSN
capability bits that reveal whether an access point mandates 802.11w Protected
Management Frames, which defeats deauth. The passive tool already answers "is this
network exposed to deauth" without transmitting. T12 is worth its cost only where
the operator needs the handshake now, not where they need the exposure answer.

### Approved decisions

A requirements survey settled four decisions. Each one binds the design and the
architecture.

| Decision | Choice |
| --- | --- |
| Scope | The active mode is opt-in. The passive tool stays the shipped default. |
| Build | A separate opt-in transmit build target. The default image stays provably receive-only. |
| Policy | A tiered acceptable use policy: the passive policy, plus an active section with its own limits and an operator attestation. |
| Safety envelope | Targeted unicast deauth only; bounded burst and a hard per-round transmit cap; a kill switch and auto-stop on capture; a transmit audit log. |

### What the mode does

The mode runs as one visit's capture mode, like Beacon and EAPOL, under the
[capture-mode contract](capture-modes-design.md#the-capture-mode-contract). It
differs from passive EAPOL in one way: it transmits a bounded deauthentication
burst at one targeted client, then captures the handshake the rejoin produces.

- The mode deauthenticates one client on the visit's approved access point. It
  sends a unicast deauthentication frame to that client's MAC address.
- The mode captures the EAPOL-Key frames of the rejoin, under the same writer and
  the same frame-type gate as passive EAPOL.
- The mode stops transmitting the instant it captures a handshake, and it never
  exceeds the per-round transmit cap.

### Active mode limits

These limits extend the four passive limits in
[acceptable use](acceptable-use.md#capture-modes-in-scope). They bind the active
mode in addition to the passive four, except that the active mode transmits.

| Limit | Rule |
| --- | --- |
| Approved target only | The mode transmits only to a client on one of the round's approved access points, which the operator owns or has written permission to test. |
| Unicast only | The mode sends a deauthentication frame to one client address. It never broadcasts a deauthentication frame. |
| Bounded transmit | The mode sends a small burst, and at most two bursts per visit, under a hard per-round transmit cap. |
| Auto-stop | The mode stops transmitting the instant it captures a handshake. A kill switch stops it at any time. |
| Audit | The journal records every transmitted frame: the count, the target access point, the target client, and the time. |
| No decryption | The mode decrypts nothing and derives no key, as passive EAPOL does not. |

### Out of scope

These stay prohibited. The design must make each one impossible or absent, not
merely discouraged.

- Broadcast deauthentication, or any transmit that hits a client the operator did
  not target on an approved access point.
- A continuous or unbounded deauthentication stream.
- Deauthenticating a device on a network the operator does not own or is not
  permitted in writing to test for active transmission.
- Any transmit other than the targeted deauthentication frame.
- Decryption, key derivation, or any offline password attempt.

### Constraints

- **Clean-room only.** pwnagotchi and esp32-marauder are both GPL-3.0. AirRounds
  is GPL-3.0-only, so copying their code is license-compatible, but the project
  keeps its code relicensable through MIT-0 contributions and does not copy GPL
  code it could not relicense; see
  [acceptable use](acceptable-use.md#adding-third-party-code). Reimplement the
  deauthentication frame from the IEEE 802.11 standard. Do not read a GPL
  implementation first, because that taints the clean-room claim. A deauthentication
  frame is a fixed structure defined by the standard, so the technique needs no
  third-party source.
- **Regulatory exposure.** The FCC treats Wi-Fi deauthentication as prohibited
  jamming under 47 U.S.C. section 333. The operator carries this risk. For a
  permitted network the operator does not own, the written permission must name
  active transmission, not testing alone. This document is not legal advice.
- **Assurance downgrade.** The passive build gate proves the absence of a
  transmit capability. An active build can prove only that the transmit path is
  confined to one reviewed file. The architecture keeps the default build's
  stronger proof intact.

### Hardware bench

The bench ran on the Devboard against an own WPA2-PSK network, with the connected
client generating uplink traffic.

| Check | Result |
| --- | --- |
| `esp_wifi_80211_tx` transmits in `WIFI_MODE_STA` with promiscuous receive on. | Pass. The transmit returned `ESP_OK`. |
| The spoofed-source deauthentication frame leaves the radio. | Pass, with the sanity-check override and `-Wl,-zmuldefs`. See [the raw-frame sanity check](#the-raw-frame-sanity-check). |
| The burst delivers three frames. | Pass. The journal recorded `tx frames=3`. |
| A full round captures the handshake. | Pass. The mode captured EAPOL messages 1 and 2, a crackable set, and auto-stopped. |
| The **Deauth** row fits the Flipper screen. | Pass, confirmed on a device screenshot. |
| The station radio emits nothing but the deauthentication burst. | Pass. No probe, authentication, or association frames during a round. |

The transmit auto-stopped on the crackable set, so a round captures EAPOL messages
1 and 2, not always all four. Messages 1 and 2 carry the ANonce, the SNonce, and
the MIC, which is the set an offline analysis needs.

Two checks stay open. An 802.11w target should produce a `not_observed` result,
not an error; the bench network does not mandate Protected Management Frames. The
version bump for the active build is a release decision; the default build stays
v0.2.

### Follow-ups

- Resolved in [T13](t13.md#w4-microsd-gate): a round started with no microSD card
  ran to completion and saved nothing, because the mount failed only at save
  time as `storage_error`. The board now runs a microSD preflight before the
  round.

### Open questions

The design and the architecture stages resolved these, and the implementation is
on the branch. The [hardware bench](#hardware-bench) passed.

| Question | Resolution |
| --- | --- |
| The radio mode for the transmit. | `WIFI_MODE_STA`, confined to `firmware/active/`; the bench confirms it. See [radio mode](#radio-mode). |
| Excluding the transmit file from the default gate, and proving confinement. | `tests/mac/test_active_transmit.py` with the include-assertion in `tests/mac/test_receive_only.py`. |
| The `poll` cadence and the round-scoped transmit cap. | `ActiveEapolMode::poll` paces the burst; `TransmitBudget`, seeded per round in `PassiveRound`, caps it. |
| The Mac check for the transmit audit. | `tools/mac/check_journal.py`. |

### References

- [Capture modes design](capture-modes-design.md): the contract, the admission
  checklist, and the Todo B slot.
- [T11 EAPOL capture](#t11-eapol-capture): the passive handshake mode this mode extends.
- [Acceptable use](acceptable-use.md): the scope, the limits, and the licensing.

## T12 architecture and code plan

This document plans the firmware, protocol, and tool changes for the
[active EAPOL mode](capture-modes-design.md#active-eapol-mode), and the order to
build them. It writes no code. The requirements are in [T12](#t12-active-eapol-capture-requirements), and the
mode behaviour is in the [capture modes design](capture-modes-design.md).

The guiding constraint is confinement. The default build stays provably
receive-only: `tests/mac/test_receive_only.py` passes against it unchanged. The
transmit path exists only in the opt-in active build, in one reviewed file outside
the default gate's scan root.

### Build layout

The active mode is a separate build, selected by a compile-time define. The two
builds share every file except the transmit path. A5 updates
[uart.md](uart.md#capture-modes) to document wire ID `0x02`, the `modes` reply byte
layout (a count byte then the ID list, so `03 00 01 02` in the active build), and
`round_status_mode` carrying `0x02`.

| Build | Define | Compiles | Gate |
| --- | --- | --- | --- |
| Default | none | `firmware/esp32/` | `test_receive_only.py`: no transmit call, `WIFI_MODE_NULL` only |
| Active | `AIRROUNDS_ACTIVE=1` | `firmware/esp32/` plus `firmware/active/` | A new active gate variant: exactly one `esp_wifi_80211_tx` call, confined to `firmware/active/` |

- The `esp_wifi_80211_tx` call site lives in `firmware/active/deauth_tx.h`, outside
  the `firmware/esp32/` tree the default gate scans. The default build never
  compiles it, and the default gate never sees it, so the default build stays
  provably receive-only.
- `make embedded` builds and gates both images every run. The default invocation
  stays as it is; an added active invocation passes `--library firmware/active` and
  the `AIRROUNDS_ACTIVE=1` define. Both the default gate and the active gate run each
  time, so the active build is always exercised.
- The active gate variant scans `firmware/active/`. It asserts exactly one file
  holds exactly one `esp_wifi_80211_tx` call, no other transmit token
  (`esp_now_send`, `WiFi.*`, another `esp_wifi_*_tx`), and `WIFI_MODE_NULL` only,
  except the single mode-change token that step A2 may allow. It reuses the
  allowlist approach of `test_receive_only.py`.
- The separation is directory-based only. A shared `firmware/esp32/` file must
  never wrap `esp_wifi_80211_tx` in `#ifdef AIRROUNDS_ACTIVE`, and must never name
  the token, even in a comment. The default gate reads raw text, including comments
  and code the default build does not compile, so any mention there fails it.
- The active gate also asserts that no `firmware/esp32/` file includes a
  `firmware/active/` header. The token grep cannot see an include, so an accidental
  include would otherwise link the transmit path into the default image.
- The default build's assurance is the conjunction of three checks: the default
  gate finds no transmit token under `firmware/esp32/`, the active gate confines the
  one transmit call to `firmware/active/`, and no `firmware/esp32/` file includes
  `firmware/active/`.

### Radio mode

The active build opens the radio in `WIFI_MODE_STA`, not `WIFI_MODE_NULL`, so the
station interface exists for `esp_wifi_80211_tx`. The station-mode token lives only
in `firmware/active/`: the active sketch calls `PassiveVisit::setRadioMode(WIFI_MODE_STA)`,
and the active gate's mode allowlist admits it. The default build never leaves
`WIFI_MODE_NULL`.

The station radio stays up for the whole active visit, not only around the one
transmit call, so the capture runs in station promiscuous mode. The active build
calls no `esp_wifi_connect` and no `esp_wifi_scan_start`, so the station stack has
no reason to transmit on its own. The [open hardware bench](#hardware-bench)
confirms two facts before shipping: `esp_wifi_80211_tx` transmits in station
promiscuous mode, and the station radio emits nothing but the deauthentication
burst (no probe, authentication, or association frames).

### The raw-frame sanity check

A deauthentication frame spoofs its source address as the access point BSSID. The
ESP-IDF rejects such a frame: `esp_wifi_80211_tx` calls
`ieee80211_raw_frame_sanity_check`, which fails any frame whose source is not the
interface MAC, so the call returns an error and nothing leaves the radio.

The active build overrides the check with its own
`ieee80211_raw_frame_sanity_check` that returns zero, in `firmware/active/deauth_tx.h`.
The symbol exists only in the opt-in build, so the default build is unaffected.

The ESP-IDF defines the same symbol, non-weak, in `libnet80211.a`. A plain
override fails the link with a multiple-definition error. The active build passes
`-Wl,-zmuldefs` to the linker, so the override wins and the archive copy is
dropped. `tools/quality/embedded.py` sets the flag for the active build only, so
the default image never sees it.

The bench confirmed the path end to end: the transmit returned `ESP_OK`, the
deauthentication forced a client rejoin, the mode captured the EAPOL handshake,
and the journal recorded the three transmitted frames.

### Contract change: R6

The [capture-mode contract](capture-modes-design.md#the-capture-mode-contract)
gains step R6. The transmit primitive lives on the context, not on the base
contract, so the base contract stays transmit-free.

- `CaptureMode` gains `virtual void poll(uint64_t nowUs, ModeContext& ctx)`, with a
  default empty body. Passive modes do not override it. The active mode drives its
  burst from `poll`, never from `onFrame`, because `onFrame` runs in the receive
  callback and must not block or transmit.
- `ModeContext` gains `bool transmit(const uint8_t* frame, size_t len)`, plus the
  reserved `tune(channel)` and `note(key, value)`. In the default build, `transmit`
  delegates to a null transmitter and returns false, and no radio transmit call
  compiles. The active build injects a transmitter from `firmware/active/` that
  calls `esp_wifi_80211_tx`.
- `PassiveVisit` calls `poll` from the UART loop between frames, and holds the
  transmit budget. `transmit` checks and decrements it, so the per-round cap holds
  even if the mode has a defect. `PassiveVisit` is a process-lived singleton, so the
  budget does not reset by object lifetime. `PassiveRound` re-seeds it at every round
  start, through a `seedTransmitBudget(cap)` call on round-begin; the seed runs once
  per round and re-runs each round. `reset()`, which clears a visit, never touches
  the budget, so two visits in one round share one 30-frame budget and two rounds
  each get a fresh 30.

### Protocol

The active mode adds one wire ID. The [UART protocol](uart.md#capture-modes)
carries it under the existing feature bit 5.

| Item | Rule |
| --- | --- |
| Wire ID | `CaptureModeId::active = 2`, `0x02` on the wire. `uart_reply.h` adds the matching `activeModeId` constant and the `static_assert`. |
| `modes` reply | The active build lists `03 00 01 02`. The default build lists `02 00 01` and never lists `0x02`. |
| Budget | `PassiveRound::visitBudgetUs` returns 60 s for the active mode, as for EAPOL. |
| `round_status_mode` | Carries `0x02` for an active round, like any other mode. |
| Cross-build pairing | The app always carries the mode-2 descriptor and offers it only when the board lists `0x02`. An older app without the descriptor falls to `modeOf`'s neutral labels for `0x02`. |

The reply fits the 240-byte buffer: the `modes` reply gains one byte, and
`round_status_mode` already counts the mode byte.

### Flipper descriptor

`flipper/capture_mode.h` gains one `CaptureModeInfo` for the active mode.

- The menu label is **Deauth**, which names the transmit behaviour at the point of
  selection. It is six characters, like the other mode names, so it fits the row.
- `implemented` is true and `implied` is false, so the screen offers it only on a
  board that lists `0x02`, which only the active build does. A default-build board
  shows the slot as unavailable.
- The result labels reuse the EAPOL set: success is a frame found, and the detail
  reports a handshake saved.
- There is no on-device attestation screen. The operator attestation is a policy
  step in [active operation](acceptable-use.md#active-operation), not a Flipper
  prompt.

### Journal and the Mac check

The journal records the transmit audit, and a Mac check verifies it.

- `session_journal.h` adds a transmit audit record per visit in the active build:
  the reason code, the frame count, the target BSSID, the target client MAC address,
  and a timestamp per transmitted frame. The active build's journal is format v4; the
  default build stays v3. v4 is additive, a superset of v3, so no existing reader
  needs a migration, and only the new Mac verifier reads the audit.
- The capture PCAP is unchanged: it holds only the EAPOL-Key frames, which
  `check_pcap.py --eapol` already verifies.
- A Mac check verifies the audit: a `check_pcap.py` journal mode, or a separate
  script, confirms the audit names a unicast target, stays within the burst and the
  per-round cap, and matches the capture's target BSSID. The audit is the only
  record of what the mode transmitted.

### Code steps

Build in this order. Each step lands with its host tests and keeps every memory
gate green.

| Step | Depends on | Content |
| --- | --- | --- |
| A1 | None | Contract R6: `poll` on `CaptureMode` (default empty), `ModeContext` with a null-transmitter `transmit`, `tune`, `note`. `PassiveVisit` calls `poll`; `PassiveRound` re-seeds the transmit budget each round. The shared tree gains no transmit call or token. Tests: `poll` runs, passive modes unaffected, default `transmit` returns false, two visits share one budget while two rounds each reset, and `test_receive_only.py` and the full passive suite stay green after the shared-tree change. |
| A2 | None | Radio mode: the active build opens `WIFI_MODE_STA`, confined to `firmware/active/`; see [radio mode](#radio-mode). The [hardware bench](#hardware-bench) confirms the station transmit and that the station stack emits nothing else. |
| A3 | A1, A2 | Build and gates: `firmware/active/deauth_tx.h` with the deauthentication frame builder and the one `esp_wifi_80211_tx` call. The `AIRROUNDS_ACTIVE` build in `embedded.py`. The active gate variant `tests/mac/test_active_transmit.py`. The default gate stays green. |
| A4 | A1, A3 | Active mode logic: `ActiveEapolMode` reuses the EAPOL capture, adds target discovery from an uplink `addr2` with the group, BSSID, and zero rejections, the burst state machine in `poll` (up to two bursts, 5 s apart), capture-before-transmit, auto-stop, and a `done()` override that finishes the visit on a crackable set (message 1 with a PMKID, or messages 1 and 2 from one client). Tests: target selection, burst bounds, round cap, auto-stop, early finish, and the deauthentication frame bytes, written clean-room from the IEEE 802.11 standard. |
| A5 | A3, A4 | Protocol and descriptor: wire ID `0x02`, the `modes` reply (`03 00 01 02` in the active build), the budget, `round_status_mode`, the `uart.md` wire-format update, the Flipper descriptor and labels, and the cross-build pairing. Tests: labels, availability, and the `modes` parse. |
| A6 | A4 | Journal audit: the active build emits format v4 with the appended audit record; the default build stays v3. The Mac audit verifier. Tests: the audit fields, the verifier, and the default journal unchanged at v3. |
| A7 | A1 to A6 | Acceptance: `make check`, `make asan`, `make tsan`, and `make embedded` for both builds; the default gate passes; the active gate passes; a WPA2-PSK bench run on an own network with a measured transmit; the audit verified. |

### Memory

The active mode reuses the EAPOL mode's four 512-byte frame buffers and adds a
small transmit state: the target client address, the burst counter, and the burst
timing. The ESP32 global RAM budget is 65,536 bytes, of which the firmware uses 54,256
today. The active transmit path is a separate image, so it adds nothing to the
default image. A1 adds a `poll` vtable slot and a transmitter pointer to the shared
tree, which grows the default image by a few bytes. `make embedded` is the memory
gate for both builds.

### Risks

- The active build runs the radio in `WIFI_MODE_STA` for the whole visit, so the
  station stack must not transmit on its own. The build calls no `esp_wifi_connect`
  or `esp_wifi_scan_start`; the [hardware bench](#hardware-bench)
  confirms no unsolicited emission.
- The `poll` cadence must meet the 100 ms burst spacing without blocking. The UART
  loop drives `poll`; if its period exceeds 100 ms, the burst uses a non-blocking
  timer inside the mode, still bounded by the cap.
- 802.11w Protected Management Frames defeats deauthentication. A modern target may
  produce no handshake. That outcome is `not_observed`, not an error, and the bench
  report states it.
- The active gate variant is a new source-level check. Like the default gate, it
  rests on source review, not on an RF measurement; see
  [known limits](acceptable-use.md#known-limits).

### References

- [T12 requirements](#t12-active-eapol-capture-requirements)
- [Capture modes design](capture-modes-design.md): the contract, the admission
  checklist, and the active mode entry.
- [Acceptable use: active operation](acceptable-use.md#active-operation)
- [UART protocol](uart.md#capture-modes)
