# T14 architecture and code plan

This document plans the firmware, the Flipper app, and the protocol for the
[Flipper-microSD capture fallback](t14.md), and the order to build them. It
writes no code. The requirements are in [T14](t14.md).

T14 adds one new protocol exchange and one conditional save path. The board
already holds a round's frames in RAM and generates the PCAP on demand. When the
round saves to the Flipper card, the board builds that PCAP in RAM instead of on
`/sd`, and the Flipper pulls it in text-encoded chunks. The destination is a flag
the Flipper sets in the start command. The seal, the CRC verify, and the file
publish move to the Flipper for that destination.

The change is receive-only. It adds no radio call, so
`tests/mac/test_receive_only.py` stays green. The shared `firmware/esp32/uart/`
headers are the source of truth; `tools/quality/check.py` re-vendors the
`flipper/shared/` mirrors, so every protocol edit lands on the firmware copy.

## One wire, one new exchange

The capture pull rides the existing AirRounds ASCII protocol in [uart.md](uart.md).
The Flipper is the host and issues every request; the board is the responder and
only ever replies. So the board never pushes the capture. The Flipper pulls it
with a new read verb, one chunk per request, after the visit seals.

The pull runs only while the round is `finalizing`. The board holds the sealed
PCAP in RAM and serves the requested byte range. This inverts the `card` and
`selftest` guard, which reject while a round runs; `capture_read` is valid only
while a visit waits to save.

## Protocol change: feature bit 7

The capture pull rides a new feature bit, so an older board or app keeps the
board-card-only behaviour.

| Item | Rule |
| --- | --- |
| Feature bit | Bit 7, mask `0x80`, adds the capture pull. It is the last free bit in the 8-bit `features` field. See [risks](#risks). |
| `dest` start flag | The `start` command takes an optional `dest <id>` tail: `0` board, `1` Flipper. A missing flag means board, so an older app is unchanged. |
| `capture_read` command | A read request, valid only while a visit finalizes. It returns a byte range of the sealed PCAP, hex-encoded. A read at or past the end returns the `{size, crc}` seal in its own reply, with no data. |
| `capture_ack` command | A mutate request. The Flipper reports `ok` or `err` after it seals the file. The board maps it to the visit outcome. |
| Older board | A board without bit `0x80` rejects `dest 1`, `capture_read`, and `capture_ack` with `bad_request`. The app offers no Flipper destination and keeps the T13 card gate. |

The board advertises bit 7 in the hello features, assembled in `uart_protocol.h`.
The Flipper caches it in `acceptHello`, beside the existing feature flags.

## Firmware: the RAM capture and the drain

Three firmware changes, all in `firmware/esp32/`, all receive-only.

### Destination flag and the card gate

`uart_protocol.h` parses a `dest <id>` tail on the round-start grammar. The
`mode <id>` tail is terminal today: it breaks and requires the end of the fields.
T14 restructures that tail loop so `mode` and `dest` compose, then carries the
destination into the round. `PassiveRound` holds it for the whole round.

`advancePreparation()` gates the board card only when the destination is board.
Today it fails `storage_error` before the radio opens when the board reports a
self-test feature and no mounted card. T14 makes that clause fire only for a
board destination; a Flipper destination skips the board-card requirement.

### The RAM PCAP

For a Flipper destination, `save()` does not mount the card, write `/sd`, or
spawn the save task. The UART task builds the sealed PCAP inline, so the task
that serves `capture_read` owns the buffer and no second task shares it. It
writes the PCAP into a fixed RAM buffer through a new memory `File` backend for
`PcapCapture`, which is templated on its `File` type today. The frame-type gates
in `pcap_record.h` still run. It computes the `{size, crc}` seal with the same
`Crc32` the card path uses.

The visit outcome stays `none` through the build and the drain. A ready flag,
owned by the UART task, marks the buffer built. The board destination keeps its
save task unchanged.

The buffer is sized to the largest capture the build's modes produce. A passive
EAPOL capture is 2136 bytes and a beacon capture 2344 bytes; the opt-in active
build adds the target beacon, for 4456 bytes. The buffer is a fixed member, so a
capture over the cap fails the round before it listens, not at save time.

### The drain

`capture_read <offset>` returns a hex-encoded byte range from the RAM buffer. The
reply envelope is fixed at 94 bytes during finalize, and `finishReply` caps the
line at 238, so a data chunk fits 64 raw bytes as 128 hex characters. The bench
tunes the chunk down for margin, not up. A `capture_read` at or past the end
returns the `{size, crc}` seal in its own reply, so a data chunk never shares the
line with the seal.

The visit save stays pending across the pull. `beginSave()` sets the outcome to
`none`, and `updateSaveResult()` holds `State::finalizing` while the outcome is
`none`. For a Flipper destination the board keeps the outcome `none` until the
`capture_ack` arrives. The pull arms its own deadline when it begins, because the
round budget times the observation, not the transfer. The deadline aborts a stuck
pull with `storage_error`, so a Flipper that stops draining does not hang the
round.

`capture_ack <id> <slot> <status>` sets the outcome: `ok` to `saved`, `err` to
`storage_error`. The Flipper holds the authority, because it runs the seal.

## Flipper app: destination, pull, and the seal

`flipper/session_client.h` gains the destination choice, the drain loop, and the
Flipper-side seal. `flipper/airrounds.cpp` shows the destination and the result.

### Destination and the pull

Before a round, the Flipper reads the board card with `card` and checks its own
card. A mounted board card selects board; no board card and a present Flipper
card select Flipper; neither refuses, as T13 does. The Flipper sends the choice
as the `dest` flag on the round-start command.

The `Request` enum gains `capture_read` and `capture_ack`. The poll ladder runs a
drain loop like `scan_read`: on each reply the Flipper requests the next range at
once, not at the idle poll interval, so the transfer does not stall between
chunks.

### The seal on the Flipper card

The Flipper writes captures under `APP_DATA_PATH("captures/")`, a new subdirectory
that avoids the `profile-a`, `profile-b`, and firmware-image names. It reuses the
board file name, `visit-<boot>-<session>[-slot].pcap`.

The Flipper rebuilds the seal the board card path runs on disk:

1. Write the hex-decoded bytes to a `.part` file with `storage_file_write`.
2. Verify the file against the seal `{size, crc}` with `pcap::validate` from the
   vendored `pcap_format.h`.
3. Rename `.part` to the final name with `storage_common_rename`, so a partial
   file never seals.

A CRC mismatch, a short write, or a full card removes the `.part` file, sends
`capture_ack err`, and shows the visit as `storage_error`. A verified file sends
`capture_ack ok` and writes the journal line with the Flipper destination.

The Flipper writes the session journal in the T11 format v3, under
`APP_DATA_PATH("captures/")` beside the capture. A Mac then checks the file and
the log the same way it checks a board-card round.

`storage_common_rename` and `storage_common_mkdir` are new to `flipper/`; neither
is in the host storage stub. The stub also replaces the whole file on each
`storage_file_write` and reads from byte zero, so it cannot model the chunked
`.part` build. A4 adds the rename, the mkdir, and sequential writes to the stub,
or the seal publish has no host test.

### The self-test destination

**Test board** composes the destination the next round uses. The board self-test
reports its own card mount, as in T13. The Flipper sets the field to `board` when
the board card mounts, or `flipper` when it does not and its own card is present.

For a Flipper destination the Flipper runs its own write check on its card, so
the self-test proves that card is writable. The screen shows the destination
before the next round.

## The capture pull sequence

The exchange for one Flipper-destination visit, after the visit seals in RAM.

| Step | Request | Reply |
| --- | --- | --- |
| Drain | `capture_read <offset>` | A hex byte range. The Flipper writes it to the `.part` file and advances the offset. |
| Seal | `capture_read <offset>` at the end | The `{size, crc}` seal only, no data. |
| Verify | none | The Flipper validates the `.part` file and renames it, or removes it. |
| Acknowledge | `capture_ack <id> <slot> <status>` | The board sets the visit outcome and finalizes the point. |

## Code steps

Build in this order. Each step lands with its host tests and keeps every memory
gate green.

| Step | Depends on | Content |
| --- | --- | --- |
| A1 | None | Protocol and selection: feature bit 7, the `dest <id>` start flag on both sides, the conditional board-card gate in `advancePreparation()`, and the Flipper destination selection — read the board card, check its own card, and refuse only when neither is present. Tests: `dest` parse in `protocol_test.cpp`; the gate conditional and a Flipper-destination preflight in `passive_round_test.cpp`; the selection and the neither-card refusal in `ui_emulator_test.cpp`. |
| A2 | A1 | RAM capture and drain: a memory `File` backend for `PcapCapture`, the in-RAM sealed PCAP built inline on the UART task from the `RecordSource`, the `{size, crc}` seal reply, the `capture_read` verb, the pending-until-ack save, and the finalize deadline. Tests: RAM-backend PCAP and seal in `pcap_capture_test.cpp`; `capture_read` dispatch in `selftest_test.cpp`; pending save in `passive_round_test.cpp`. |
| A3 | A2 | Back-channel: the `capture_ack` mutate verb and the outcome mapping. Tests: `capture_ack` to `saved` and `storage_error` in `passive_round_test.cpp`. |
| A4 | A2, A3 | Flipper pull and seal: the `capture_read` and `capture_ack` requests, the drain loop, the hex decode, `storage_common_mkdir`, `storage_common_rename`, and sequential writes in `flipper/` and the host stub, the `.part`-to-`.pcap` publish under `captures/`, and the format v3 journal line. Tests: drain and CRC verify in `flipper_client_test.cpp`; the capture directory, the seal, and the journal in `ui_emulator_test.cpp`. |
| A5 | A1, A4 | Self-test and UI: the destination field, the Flipper-card write check, and the screens that show the destination and a per-visit error. Tests: the destination rows in `ui_emulator_test.cpp`. |
| A6 | A1 to A5 | Acceptance: `make check`, `make asan`, `make tsan`, and `make embedded` pass; `test_receive_only.py` stays green; a Flipper-written file passes `test_check_pcap.py`; a bench run captures a handshake to the Flipper card with the board card removed, with the transfer time measured. The [T14 acceptance criteria](t14.md#acceptance-criteria). |

## Memory

The RAM PCAP buffer is the one new allocation on the board. It is a fixed member
sized to the build's largest capture: 4456 bytes in the opt-in active build, 2344
bytes in the passive build. It sits beside the mode's existing record buffers, so
`make embedded` is the gate. The board streams chunks from the buffer, so the
drain adds one chunk-sized line, not a second copy.

The Flipper holds one file handle and one chunk buffer during the drain, so its
RAM is one chunk plus the decode buffer. The `.fap` stack budget is the gate; A4
confirms the drain fits it.

## Risks

- **Feature field exhausted.** Bit 7 (`0x80`) is the last free bit in the 8-bit
  `features` field. A later phase that adds a feature must widen the field or
  reclaim a bit, which is a protocol-version change.
- **Drain throughput.** An active capture is 4456 bytes, about 8.9 KB hex-encoded
  on the wire. At 115200 baud the data is under a second, but per-chunk
  round-trips add to it. The drain loop MUST issue `capture_read` back-to-back,
  not at the 350 ms idle poll, or the transfer overruns the finalize budget. The
  bench tunes the chunk size and the cadence.
- **Flipper card removed or full mid-drain.** A removed or full card fails the
  write. The Flipper sends `capture_ack err`, and the board finalizes the visit
  as `storage_error`. The finalize timeout covers a Flipper that stops mid-drain.
- **Host stub gaps.** `storage_common_rename` and `storage_common_mkdir` are not
  in the host storage stub. Without them the Flipper seal publish has no host
  test, so A4 adds both to the stub.
- **UART bit error.** The [T13 bench][t13-bench] saw one undetected UART bit
  error. The `{size, crc}` seal catches it on the Flipper; a failed verify fails
  the save with no false seal.
- **Shared-header drift.** The protocol edit lands on the `firmware/esp32/uart/`
  source of truth. `tools/quality/check.py` re-vendors the `flipper/shared/`
  mirror, and a manual edit to the mirror fails the gate.

## References

- [T14 requirements](t14.md)
- [UART protocol](uart.md): the ASCII protocol and the feature bits.
- [T13 architecture](t13-architecture.md): the self-test and the card gate T14
  extends.
- [Capture modes design](capture-modes-design.md): the modes whose records the
  RAM PCAP regenerates.
- [Acceptable use: data handling](acceptable-use.md#data-handling): the retention
  both cards hold.
- [Development plan](plan.md)

[t13-bench]: t13.md#bootloader-entry-on-this-devboard
