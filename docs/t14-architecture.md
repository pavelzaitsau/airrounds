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
`tests/mac/test_receive_only.py` stays green. The shared `firmware/esp32/`
headers (`uart/` and `storage/pcap_format.h`) are the source of truth, so every
shared edit lands on the firmware copy. `tools/quality/check.py` runs
`tools/ci/vendor_flipper_shared.py --check`, which fails when a
`flipper/shared/` mirror drifts from its firmware source.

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
board-card-only behaviour. The wire grammar of the `dest` tail, the `dest 1`
marker, `capture_read`, its `capture` and `capture_seal` replies, `capture_ack`,
and the pull deadline is in
[UART protocol: Flipper-card capture destination](uart.md#flipper-card-capture-destination).
This section maps that grammar to the code.

| Item | Code |
| --- | --- |
| Feature bit | Bit 7, mask `0x80` (`flipperCaptureFeature` in `uart_reply.h`). It is the last free bit in the 8-bit `features` field. See [risks](#risks). |
| `dest` tail | `parseStartTail()` in `uart_protocol.h` parses `mode` and `dest` for `start` and `round`. |
| `dest 1` marker | `appendRoundMarkers()` writes it for a running or finalizing Flipper-destination round only. The client remembers the round from the accepted Start or from the marker, and writes its journal when the round ends. |
| `capture_read` | `readCapture()` validates the request; `appendCapture()` writes the chunk or the seal. |
| `capture_ack` | `acceptCaptureAck()` validates the slot and verdict; `mutate()` caches the reply, so a retry stays idempotent after the round moves on. |
| Older board | A board without bit `0x80` returns `bad_request` for a `start` or `round` line with `dest`, for `capture_read`, and `capture_ack`, and sends no `dest` marker. The app offers no Flipper destination and keeps the T13 card gate. |

The board advertises bit 7 in the hello features, assembled in `uart_protocol.h`.
The Flipper caches it in `acceptHello`, beside the existing feature flags, and
sets `supportsFlipperCapture_` only when bit 5 is also set. The
[UART protocol](uart.md#flipper-card-capture-destination) states why.

## Firmware: the RAM capture and the drain

Four firmware changes, all in `firmware/esp32/`, all receive-only.

### Destination flag, retry check, and card gate

`uart_protocol.h` restructures the `start()` tail loop so both `start` (single
target) and `round` accept optional `dest <0|1>`, and `round` composes `mode`
and `dest` in either order without duplicates. `startSession()` compares
`profile`, `mode`, and `dest` on a retry of the active `session_`, returning
`Code::conflict` if `dest` differs.

`VisitBackend` gains `selectDestination(uint8_t dest)` (default no-op), called
in `PassiveRound::start()` beside `selectMode()`. `PassiveRound` holds the
destination for the whole round. `advancePreparation()` gates the board card
(`visit_.supportsSelfTest() && !visit_.cardMounted()`) only when the
destination is board (`0`); a Flipper destination (`1`) skips the `/sd` check.

### Skipping the board journal on Flipper rounds

Today `PassiveVisit::beginRound()` and `PassiveVisit::beginJournal()` spawn
`journalTask` to mount `/sd` and write `.log.open` / `.log` on every round.
When the destination is Flipper (`1`), `PassiveVisit` skips `scheduleJournal()`
in both hooks, leaves `journalPending()` false, and reports
`JournalState::none`. Without this, a card-less board stalls on `mountCard()`,
sets `JournalState::failed`, and causes the Flipper UI to show `"Log failed"`.

### The RAM PCAP

For a Flipper destination, `PassiveVisit::beginSave()` does not mount `/sd` or
spawn `saveTask`. Once `mode_->finish()` returns `ModeResult::found`, the UART
task builds the sealed PCAP inline so the task serving `capture_read` owns the
buffer with no shared-task synchronization.

To reuse `pcap_record.h`'s frame-type gates (`recordsAllowed`, `enqueueRecords`)
without `SdFile`'s POSIX path assumptions or `publishSeal`'s `.ok`/`.ok.part`
file I/O, A2 templates `pcap_record.h`'s internal capture helpers
(`RecordCapture`, `drainRecordBlock`, `enqueueBlock`, `enqueueRecord`,
`enqueueRecords`, `writePcapRecords`) on `File = SdFile`, and exposes a
lightweight RAM writer/file adapter (avoiding `std::string` heap allocations and
keeping UART-task stack frames well below `memory.py`'s 1024-byte
`ESP32_FRAME_LIMIT`). It computes the `{size, crc}` seal with `pcap::Crc32` and
validates the finished RAM buffer with `pcap::validate` before marking the
capture ready.

The fixed RAM buffer in `PassiveVisit` is sized by `static_assert` to the
largest capture the build's modes can produce: 2344 bytes in the passive build
and 4456 bytes in the opt-in active build. The per-mode derivation of these two
sizes lives in the
[restricted capture document](handshake-and-deauth.md#capture-ram-sizing).
Because the buffer fits every valid capture by construction, a normal round never overflows
it; a defensive runtime size check in `beginSave()` fails with
`Outcome::storage_error` without serving a truncated buffer.

### The drain and pull deadline

`PassiveRound::endObservation()` holds `State::finalizing` and `Outcome::none`
while `visit_.saveResult() == Outcome::none`. For a Flipper destination,
`saveResult()` stays `none` until `capture_ack` arrives or the pull deadline
expires. Because `PassiveVisit` skips `scheduleJournal()` on `dest 1`,
`PassiveRound::finish()` exits `finalizing` immediately on `updateJournal()`,
so `state == State::finalizing` with `dest == 1` unambiguously indicates a
capture staged in RAM waiting for pull/ack.

`PassiveRound::armPull()` starts the pull clocks after `beginSave()` stages the
capture. Each valid `capture_read` calls `capturePulled()`, which resets the
idle clock; the total clock bounds a slow or looping drain. The limits are in
[UART protocol](uart.md#flipper-card-capture-destination). On expiry,
`PassiveRound::updateSaveResult()` drops the staged buffer and calls
`fail(Outcome::storage_error)`. The whole round then ends in `error` with
`storage_error` on the current point, and the remaining points do not run. A
stalled Flipper therefore never hangs the board. A `round_stop` arriving during
`finalizing` sets `stopRequested_` (as today), so the active pull still
finishes through `capture_ack` and later points are skipped.

## Flipper app: destination, pull, and the seal

`flipper/session_client.h` gains the destination choice, the drain loop, and the
Flipper-side seal. `flipper/airrounds.cpp` shows the destination and the result.

### Destination, pull, and reconnect recovery

After each `hello`, the Flipper reads the board card with `card`. When a round
starts, it probes its own microSD by creating and removing a file under
`APP_DATA_PATH`. A mounted board card selects `board` (`0`). On a board with
bits 5 and 7, no board card and a present Flipper card select `flipper` (`1`).
Neither card, or no board card on a board without both bits, refuses Scan and Capture with `Page::card`. The Flipper sends
the choice as the `dest` flag on `start` / `round`.

The `Request` enum gains `capture_read` and `capture_ack`. Because their
replies carry no `aps` fields (`hasRound == false`), `SessionClient::routeReply()`
dispatches them to dedicated `acceptCaptureRead()` and `acceptCaptureAck()`
handlers rather than `acceptStatus()`, and `mutationPending()` includes
`Request::capture_ack`.

When a bit-7 status reply reports `state == State::finalizing` and `dest == 1`
(not yet pulled for this visit/slot), the Flipper runs a drain loop like
`scan_read`: setting `wait_ = {now, 0}` on each `capture_read` reply so the
next chunk issues on the very next 50 ms tick rather than waiting for the
350 ms idle poll. A non-`ok` `capture_read` reply (such as `bad_request` after a
pull timeout) aborts the local pull, removes `captures/pull.part`, and polls `status` rather
than dropping the link. Because `round_status_mode` carries `dest 1` for a
Flipper-destination round and no marker for a board round, a Flipper that
reconnects mid-finalize knows whether to start a fresh pull from offset `0`
(overwriting `captures/pull.part` via `FSOM_CREATE_ALWAYS`) or wait for a board
`/sd` save without sending `capture_read`. A pull cut off by a lost link or by
app exit removes `captures/pull.part` at once (`dropPartialPull()`).

### The seal and journal on the Flipper card

The Flipper writes captures under `APP_DATA_PATH("captures/")`, a new subdirectory
that avoids the `profile-a`, `profile-b`, and firmware-image names. It reuses the
board file name, `visit-<boot>-<session>[-slot].pcap`.

The Flipper rebuilds the seal the board card path runs on disk:

1. Ensure `APP_DATA_PATH("captures")` exists with `storage_common_mkdir`,
   treating `FSE_OK` and `FSE_EXIST` as success.
2. Open the fixed staging path `captures/pull.part` (`FSAM_WRITE,
   FSOM_CREATE_ALWAYS`), write the hex-decoded chunks sequentially, then call
   `storage_file_sync` and `storage_file_close`.
3. Reopen `pull.part` read-only through `CaptureReadFile`, a small adapter
   around Flipper's `Storage`/`File*`, and verify `{size, crc}` with
   `pcap::validate` from `shared/pcap_format.h` (newly vendored by
   `vendor_flipper_shared.py`).
4. Publish the verified file with `storage_common_rename` (removing any stale
   target first if `FSE_EXIST` occurs), leaving no `.pcap.ok` receipt.

A CRC mismatch, a short write, a full card, or a failed sync/close/rename
removes `pull.part` (`storage_common_remove`) and sends
`capture_ack <slot> err`. The board then ends the whole round in `error`, with
`storage_error` on the current point. A verified rename sends
`capture_ack <slot> ok`. If the board rejects that `ok` because its pull
deadline expired, the client removes the `.pcap` it just published, so the
point the board records as `storage_error` leaves no sealed file. An `ok` ack
lost with the link has the same result: when the round ends, the client removes
every published capture whose point the board did not save.

Because the Flipper does not receive board-side radio counters (`observed_frames`,
`accepted_frames`, microsecond listen timestamps, `build`, `revision`) or active
`tx` audit frames (`txFrames`, `txReason`, `txClient` — client MAC addresses also
stay off the Flipper per [acceptable use](acceptable-use.md#capture-modes-in-scope)),
it writes a distinct Flipper-side journal once per finished round at
`APP_DATA_PATH("captures/session-<boot>-<session>.log")` (staged via the fixed
path `captures/session.log.part` -> `storage_common_rename`) using
`format=airrounds-session-flipper-v1` and `dest=flipper`, recording
firmware/app version, mode, boot/session, state, outcome, and per-point BSSID,
channel, outcome, verified byte count, and PCAP filename. Active `tx` audit
lines and `tools/mac/check_journal.py --require-audit` remain board-card-only.

The client makes one journal write attempt per session. A failed attempt makes
`journalState()` report `failed`, and the result screen shows
**Session log failed**. If `session-<boot>-<session>.log` already exists, the
client keeps it and writes nothing: a relaunched app that re-polls the finished
round knows no pulled sizes, so its journal would be less complete. The client
checks with `storage_common_exists()` first, because `storage_common_rename()`
overwrites its target in the 1.5.1 SDK.

The host stub `tests/flipper/storage/storage.h` models the SDK calls the pull
uses: `storage_common_rename()` that overwrites its target,
`storage_common_exists()`, `storage_common_mkdir()`, sequential write and read
cursors, and full-card, short-write, and failed-open faults.

### Self-test destination and UI updates

**Test board** composes the destination the next round uses and refreshes
`cardState_` from the board self-test result:

- Board card mounted: `Dest: board`; the board runs all four checks.
- Board card absent + Flipper card present + bit-7 board: `Dest: flipper`; the
  Flipper runs a header write/readback/remove check on
  `APP_DATA_PATH("captures/selftest.pcap")` and sets the `Write` row to `Pass`
  or `Fail`.
- Neither card present (on bit-7): `No card` (destination `none`); `Write` stays
  `Blocked`.
- Pre-bit-7 board with board card absent: keeps T13 `Dest: board` and does not
  run the Flipper write check; `Write` stays `Blocked`.

Because `Frame::rows` holds 4 rows (`Row rows[4]`) and 4 compact rows fill the
64 px display, `showTestBoard` displays the destination in `frame.titleRight`
rather than adding a 5th row.

A5 updates the hardcoded board-SD UI strings across `flipper/airrounds.cpp` and
`flipper/ui_state.h`: `Page::file` (`"Flipper SD file"` and `captures/` path
prefix), `showOutcome` (`"Check Flipper SD"` vs `"Check board SD"`),
`showStatus` (`"Saving to Flipper SD"` vs `"Saving to board SD"`), and
`showCard` (board or Flipper microSD prompt on bit-7 boards).

## The capture pull sequence

The exchange for one Flipper-destination visit, after the visit seals in RAM.

| Step | Request | Reply |
| --- | --- | --- |
| Drain | `capture_read <offset:04x>` | `capture <offset:04x> <hex>`. Flipper writes decoded bytes to `pull.part` and advances offset. |
| Seal | `capture_read <offset:04x>` at end | `capture_seal <size:08x> <crc:08x>`, no data. |
| Verify | none | Flipper syncs/closes `pull.part`, runs `pcap::validate`, and renames to `.pcap`, or removes `pull.part`. |
| Acknowledge | `capture_ack <slot:02x> <ok\|err>` | `ok`: the board marks the point `saved`, then starts the next point or ends the round. `err`: the board marks the point `storage_error` and ends the whole round in `error`; the remaining points do not run. |

## Code steps

Build in this order. Each step lands with its host tests and keeps every memory
gate green.

| Step | Depends on | Content |
| --- | --- | --- |
| A1 | None | Protocol and selection: feature bit 7 (`0x80`), `dest <0\|1>` tail parsing on `start` and `round`, `dest` retry conflict check, `dest` marker in `round_status_mode`, conditional board-card gate in `advancePreparation()`, skipping board `/sd` journal on `dest 1`, `uart.md` protocol update, and Flipper destination selection (`card` + `storage_sd_status`, refusing only when neither is usable). Tests: `dest` parse/conflict and `round_status_mode` length in `protocol_test.cpp`; conditional gate in `selftest_test.cpp`; selection and refusal in `ui_emulator_test.cpp`. No host test covers the skipped board journal, which lives in `PassiveVisit`. |
| A2 | A1 | RAM capture and drain: template `pcap_record.h` on `File`, build the in-RAM sealed PCAP inline on the UART task into the fixed buffer (2344 B passive / 4456 B active), `capture <offset> <hex>` and `capture_seal <size> <crc>` replies, `capture_read` verb, pending-until-ack save, and 15 s idle / 30 s total pull deadline. Tests: RAM-backend PCAP and seal in `pcap_capture_test.cpp`; `capture_read` dispatch and bounds in `selftest_test.cpp` / `protocol_test.cpp`; pending save and deadline in `passive_round_test.cpp`. |
| A3 | A2 | Back-channel: `capture_ack <slot> <ok\|err>` mutate verb, outcome mapping, and `round_stop` interaction during pull. Tests: `capture_ack` to `saved` / `storage_error`, slot mismatch, and retry idempotency in `passive_round_test.cpp` and `protocol_test.cpp`. |
| A4 | A2, A3 | Flipper pull and seal: `capture_read` and `capture_ack` in `SessionClient` (`acceptCaptureRead()`, `acceptCaptureAck()`, `mutationPending()`, and reconnect recovery via `round_status_mode` `dest`), `shared/pcap_format.h` vendoring + `CaptureReadFile` adapter, `storage_common_mkdir`, `storage_common_rename`, `storage_sd_status`, `FSE_EXIST`, and sequential I/O in `tests/flipper/storage/storage.h`, `captures/pull.part`-to-`.pcap` publish under `captures/`, and `format=airrounds-session-flipper-v1` journal. Tests: drain, timeout recovery, reconnect, and CRC verify in `flipper_client_test.cpp`; capture directory, seal, fault injection, and journal in `ui_emulator_test.cpp`. |
| A5 | A1, A4 | Self-test, UI, and docs: `titleRight` destination indicator and Flipper-card write check in `Test board`, destination-aware `Page::file` / `showOutcome` / `showStatus` / `showCard` strings, plus updates to `docs/capture-modes-design.md` and `docs/acceptable-use.md` (Flipper retention and safeguards). Tests: destination rows and error screens in `ui_emulator_test.cpp`. |
| A6 | A1 to A5 | Acceptance: bump `firmware_version.h` and `application.fam` to `0.4`, pass `make check`, `make asan`, `make tsan`, and `make embedded` (within ESP32 and Flipper stack/RAM budgets); `test_receive_only.py` stays green; Flipper-written captures pass `tools/mac/check_pcap.py` (with unit coverage in `tests/mac/test_check_pcap.py`); run WPA2-PSK bench with board card removed and measure pull wall time. |

## Memory

The RAM PCAP buffer is the one new allocation on the board. It is a fixed member
sized to the build's largest capture: 4456 bytes in the opt-in active build, 2344
bytes in the passive build. It sits beside the mode's existing record buffers, so
`make embedded` (`tools/quality/memory.py`) is the gate for both global RAM (64
KiB budget) and UART-task stack frames (1024-byte `ESP32_FRAME_LIMIT`). The board
streams chunks from the buffer, so the drain adds one chunk-sized line, not a
second copy.

The Flipper holds drain buffers on the heap (`App` / `SessionClient`) and one
open file handle during the drain. `pcap::validate` uses ~300 bytes of stack
(`buffer[256]`, `header[24]`, `record[16]`) on the Flipper app thread
(`stack_size = 4096`, AirRounds frame budget = 2048 bytes in `memory.py`); A4
verifies via `make embedded` whether the drain fits or bumps `stack_size` in
[application.fam](../flipper/application.fam).

## Risks

- **Feature field exhausted.** Bit 7 (`0x80`) is the last free bit in the 8-bit
  `features` field. A later phase that adds a feature must widen the field or
  reclaim a bit, which is a protocol-version change.
- **Drain throughput.** The active buffer cap is 4456 bytes, about 8.9 KB hex-encoded
  on the wire (70 chunks of up to 64 bytes + 1 seal + 1 ack = 72 round-trips).
  Because `airrounds.cpp` ticks `SessionClient` every 50 ms (`furi_ms_to_ticks(50)`),
  one request per tick sets a ~3.6 s floor, before Flipper SD write/sync
  latency. The measured rate is in [T14 open questions](t14.md#open-questions).
  Keeping `wait_ = {now, 0}` on each `capture_read` avoids adding
  350 ms idle poll delays, and the 15 s idle / 30 s total board pull deadline
  gives headroom; the bench measures real wall time and may tune the chunk size
  or tick pump if needed.
- **Flipper card removed or full mid-drain.** A removed or full card fails the
  write, sync, or verify. The Flipper deletes `pull.part` and sends
  `capture_ack <slot> err`. The board ends the round in `error`, with
  `storage_error` on the current point. The 15 s idle / 30 s total pull deadline
  covers a Flipper that disconnects or stops mid-drain, with the same result.
- **Host stub gaps.** `storage_common_rename`, `storage_common_mkdir`,
  `storage_sd_status`, `FSE_EXIST`, and sequential write/read cursors are not in
  `tests/flipper/storage/storage.h`. A4 adds all of them plus fault injection so
  the Flipper seal publish and full-card error path are tested on the host.
- **UART bit error.** The [T13 bench][t13-bench] saw one undetected UART bit
  error. The `{size, crc}` seal catches it on the Flipper; a failed verify fails
  the save with no false seal.
- **Shared-header drift.** The protocol edit lands on `firmware/esp32/` (`uart/`
  and `storage/pcap_format.h`). `tools/quality/check.py` runs
  `tools/ci/vendor_flipper_shared.py --check`, which fails when a
  `flipper/shared/` mirror differs from its firmware source, including after a
  manual edit to the mirror.

## References

- [T14 requirements](t14.md)
- [UART protocol](uart.md): the ASCII protocol and the feature bits.
- [T13 architecture](t13-architecture.md): the self-test and the card gate T14
  extends.
- [Capture modes design](capture-modes-design.md): the modes whose records the
  RAM PCAP regenerates.
- [Acceptable use: data handling](acceptable-use.md#data-handling): the retention
  both cards hold.

[t13-bench]: t13.md#bootloader-entry-on-this-devboard
