# AirRounds UART protocol v1

ESP32-S2 runs one passive round at a time. It listens for one beacon per
access point. The client controls the round over UART. Copy each PCAP and
its receipt from the SD card. `saved` in this protocol confirms the beacon
file.

## Connect

Use UART0 at 115200 baud with 8 data bits, no parity, and 1 stop bit.
Use 3.3 V logic and a common ground. Connect ESP32-S2 GPIO 43 (TX) to
Flipper pin 14 (RX) and GPIO 44 (RX) to Flipper pin 13 (TX).

Send ASCII frames with one space between fields and a line feed at the end.
Requests begin with `@` and have up to 151 bytes between the marker and line
feed. A new `@` discards any partial request. The parser also discards
a partial request if 100 ms or more pass between byte reads. Send a whole
line in one write.

The board drops malformed headers and incomplete frames. For each valid
header, it sends one reply. Read the reply from `!` through the next line
feed. A new `!` replaces any partial reply. Boot text can appear before `!`
on the same line. Allow up to 239 bytes from the reply marker through the
line feed. Replies to the original commands still fit in 127 bytes. Drop a reply if it has missing, extra, or invalid fields.

## Request and reply fields

```text
@version boot request scope command [arguments]
!version boot request scope code session state result last_mutation features
```

| Field | Meaning |
| --- | --- |
| `version` | Two lowercase hex digits. Version 1 is `01`. |
| `boot` | Sixteen hex digits. The board creates this ID at boot. Use zero in a `hello` request. |
| `request` | Sixteen hex digits. The board echoes the request ID. |
| `scope` | Eight hex digits. The board echoes the session ID from the request. |
| `session` | Eight hex digits. The latest accepted session. Zero means idle after boot. |
| `code` | Result of the command. |
| `state`, `result` | Current session state and overall result. |
| `last_mutation` | Sixteen hex digits. The highest mutation request ID processed in this boot. |
| `features` | Two hex digits. Bit 0 supports one passive visit. Bit 1 supports the round commands. Bit 2 supports the session journal status. Bit 3 supports scanning and five-point rounds. Bit 4 supports round interruption details. Bit 5 supports capture modes. Bit 6 supports the board self-test and microSD status. Bit 7 supports the Flipper-card capture pull. |

Use lowercase hex throughout. In a `hello` reply, the board sends its own
version and boot ID. Other replies echo both fields from the request.
For `hello` and `status`, use a fresh request ID with its top bit
set. Use random IDs for these reads if the client does not keep a counter
across restarts. For mutations, use IDs from
`0000000000000001` through `7fffffffffffffff`, in increasing order.

## Commands

| Command | Scope | Arguments and effect |
| --- | --- | --- |
| `hello` | Zero | Learn the boot ID, version, features, and current state. |
| `start` | Current session ID plus 1 | Send a unicast BSSID as 12 hex digits and a channel as two hex digits. Channels 1 through 13 use `01` through `0d`. |
| `stop` | Current nonzero session ID | Stop receiving, then finish saving any sample. A repeat has no further effect. |
| `status` | Zero or current session ID | Read the current state. Scope zero works before the first visit and after reconnect. |

The client starts with `hello`. Continue only after an `ok` reply for
version `01` with feature bit 0 set. Use the round commands if the reply
also sets bit 1. Treat an incompatible version or a
missing compatible reply as a failed connection.

A valid `start` uses the next session ID even if the radio fails. The board
keeps the latest session until it accepts the next one. A start for the
current session and the same target returns its state without starting
again. A start for that session with a different target returns `conflict`.
Session IDs and mutation request IDs do not wrap within a boot.

### Command codes

| Code | Meaning |
| --- | --- |
| `ok` | The command was accepted. Read `state` and `result` for the visit outcome. |
| `unsupported_version` | The request version is different from the board version. |
| `wrong_boot` | The request belongs to another boot. Send a fresh `hello`. |
| `bad_request` | The command, arguments, or request ID format is invalid. |
| `bad_target` | The address is zero or multicast, or the channel is outside 1 through 13. |
| `unknown_session` | The command's scope does not match its allowed session ID. |
| `busy` | The current visit is running or saving. |
| `conflict` | The same request ID changed content, or the current session changed target or capture mode on a retry. |
| `stale_request` | A newer mutation request ID has already reached the board. |
| `radio_error` | `scan_stop` could not shut down the scan receiver. |

### Visit status

| State | Result | Meaning |
| --- | --- | --- |
| `idle` | `none` | The board has not accepted a visit since boot. |
| `running` | `none` | The board is listening. See [observation windows](#observation-windows) for the limits. |
| `finalizing` | `none` | Reception has stopped. The save result is pending. |
| `complete` or `stopped` | `saved` or `not_observed` | The visit ended on its own or by request. A saved PCAP has a verified receipt. A visit that saved no frame of the round's mode produces no file. |
| `error` | `radio_error` or `storage_error` | The radio or storage operation failed. |

The board stops the radio before it starts SD work. Find the capture at
`visit-<boot>-<session>.pcap` on the card. Use the boot and session IDs from
the reply. The board reports `saved` after it checks the closed file and
publishes the receipt. If a stop ends a quiet visit, the reply can report
`stopped` and `not_observed` at once.

## Scan for networks

Use these commands when the board advertises feature bit 3. A scan and a
capture round share the receiver. Starting one while the other runs returns
`busy`. A scan does not write a PCAP or a session journal.

| Command | Scope | Request and arguments |
| --- | --- | --- |
| `scan` | Zero | Mutation. Start a scan with no arguments. Its request ID identifies this scan. Retrying the same command does not start over. |
| `scan_read` | Zero | Read request. Send the scan's 16-digit request ID and a zero-based, two-digit hex row index. |
| `scan_stop` | Zero | Mutation. Send the scan's 16-digit request ID to cancel it. Returns `radio_error` if cleanup fails. |

An OK `scan_read` reply appends
`scan <state> <count> <index>`. State is
`idle`, `running`, `complete`, or
`error`. Count and index are two hex digits. While waiting, or
when there are zero results, both are zero. A nonempty complete reply then
appends three fields: the 12-digit BSSID, the two-digit channel, and the
SSID encoded in lowercase hex (up to 32 bytes). A zero-length SSID is
`-`. Read indices zero through count minus one before showing
the result. The board returns at most 16 distinct BSSIDs, favoring stronger signals when the list fills.

The board hears only 2.4 GHz management beacons on channels permitted by
its configured regulatory domain. It holds the list in RAM. A new scan
replaces it. Scan IDs belong to one boot and cannot read another scan's list.

## Run more than one visit

Use these commands when the board advertises feature bit 1.

| Command | Scope | Arguments and effect |
| --- | --- | --- |
| `round` | Current session ID plus 1 | Send one to three BSSID and channel pairs in visit order, or up to five with feature bit 3. Use the same field widths as `start`. |
| `round_stop` | Current nonzero session ID | Stop reception and save any frame of the round's mode already in hand. Finish a save in progress and skip later visits. |
| `round_status` | Zero or current session ID | Read the current round and its results. Use a read request ID, as for `status`. |
| `round_status_log` | Zero or current session ID | With feature bit 2, read the round results and microSD journal status. Use a read request ID and no arguments. |
| `round_status_detail` | Zero or current session ID | With feature bit 4, read the round results and interruption detail. Includes journal status when bit 2 is set. Use a read request ID and no arguments. |

The board rejects an empty list and a repeated BSSID. A retry for the current
session uses the same pairs in the same order. The board visits the pairs
in order until the round deadline. If a point moves to a different channel,
the board still listens on the channel in the request. It reports
`not_observed` if it hears no matching beacon before the visit cutoff.
A radio or storage error ends the round.

The round commands append `aps` to an OK reply, followed by one field per
access point in visit order. A rejected reply, any non-`ok` code, carries no
`aps`, `journal`, `interrupted`, or `mode` field. Each field has 15 lowercase hex
digits. The first 12 are the BSSID, the next two are the channel, and the last is
the visit result. An idle board appends only `aps`. For example,
`aps 020000000001062 0200000000020b1` reports a save on channel 6 and
no frame on channel 11.

| Last digit | Visit result |
| --- | --- |
| `0` | No result yet. The first such point is active while the round runs or saves. After a stop, deadline, or error, remaining points were skipped. |
| `1` | `not_observed` |
| `2` | `saved` |
| `3` | `radio_error` |
| `4` | `storage_error` |

A complete or stopped round reports an overall result of `saved` if at
least one point saved a beacon. Otherwise it reports `not_observed`.
Read the `aps` fields for each result. The original `hello`, `start`,
`stop`, and `status` replies use the original fields.

A `round_status_log` reply inserts `journal <state>` before the usual
`aps` fields. `round_status_detail` inserts `interrupted <flag>` just before
`aps`, after the optional journal field. Flag `1` means Stop interrupted the
last `not_observed` point. A Stop before the first visit starts also sets flag
`1`, even after the round deadline, because no point was visited. Flag `0`
covers all other cases, including a point that finished without a beacon
before the round deadline prevented the next visit. The client can keep the interrupted point selected and mark a completed
miss **Not seen**. The existing round replies keep their formats.

| Journal state | Meaning |
| --- | --- |
| `none` | No session has started since boot. |
| `pending` | The checkpoint is being written, the round is in progress, or the final write is in progress. |
| `saved` | The final journal was verified and published on microSD. |
| `failed` | The latest journal write attempt failed. The capture has its own result in the same reply. |

With the journal feature, `running` can include the card checkpoint write
before reception begins. The checkpoint write counts toward the round
deadline. A stop during that write ends with `not_observed` for the first
point and skips later points. No listening time is recorded. If the write uses
the entire budget, the board reports `storage_error` before opening the radio.

On the card, a multi-point round uses `visit-<boot>-<session>-<slot>.pcap`.
Slots start at 1 and follow the request order. Use the matching `.pcap.ok`
receipt for each file. A round with one point uses the original file name.

## Read the firmware version

| Command | Scope | Request and arguments |
| --- | --- | --- |
| `firmware` | Zero | Read request with no arguments. Reports the board firmware version. |

An OK `firmware` reply appends `firmware <version>`, for example
`firmware 0.2`. The version holds 1 to 15 characters, digits and dots only. No
other field follows it. Firmware v0.1 is the first to answer this read, and no
feature bit announces it. An older board answers `bad_request`.

The Flipper app sends the read when **About** opens. After that, it sends it
again once after every reconnect, before the first status read. On a board that
advertises feature bits 5 and 7, the app reads the version right after `hello`,
so the Flipper session journal records it. The app shows
**Unknown** for `bad_request` or another refusal, for a reply in another form,
or for no reply within 900 ms, and keeps the link up in each case. The
exceptions are `wrong_boot`, which drops the link, and `unsupported_version`,
which marks the board incompatible, as for any other read. Unlike a failed
status read, a failed version read does not count as a lost link.

## Observation windows

Both `start` and `round` use the same listening limits. The round deadline is
the per-mode budget times the number of points, measured from the time the board
accepts the round: 10 s per point in Beacon mode, 60 s in a restricted capture mode. In Beacon
mode a visit starts with up to 5 s and can extend to 7 s for new observations;
those windows are Beacon only. A restricted-mode point listens up to its share minus a
3 s save reserve.
See the [ESP32 guide](../firmware/esp32/README.md#run-a-round-over-uart)
for the rule that decides when a Beacon observation is new.

The board can save a frame after the deadline if it accepted the frame before
the deadline. If the deadline prevents another visit from starting,
the board reports `stopped` and the unvisited points keep result digit `0`.
A round that reaches every point can report `complete` after the final save.
If setup for the first point reaches the deadline before listening starts,
the board reports `radio_error`.

## Retry and reconnect

Send one mutation at a time. If its reply is missing, resend the same
request with the original ID and bytes. The board remembers the latest
mutation code and returns it with the current state. An earlier mutation
cannot run again. A failed command with a valid mutation header and verb
also consumes its request ID.

On reconnect, send a fresh `hello`. Read `last_mutation` before choosing the
next mutation ID. Keep track of the highest ID you sent during the same
board boot. Use an ID above both values for a new command. Send a new
`status` request to recover a lost result.
If UART drops while a round runs, the board follows the same schedule and
deadline.
After reboot, the board starts idle under a new boot ID.

For each reply, check the version, boot, request ID, and echoed scope before
using its state. `hello` is the only command that accepts a new boot ID.
Use the state from matching `ok` replies. On `wrong_boot`, send a fresh
`hello`. Accept one reply per request. After a retry, send a fresh
`status` to read the latest state. Drop late replies for other requests
or sessions.

When the app starts a round with multiple points, it checks the reply
against the requested list. Later replies for that round keep the list
and its finished results fixed.

## Example

This example starts after the board boots. Send `hello` first. Replace the
sample boot ID with the value in its reply. Use the BSSID and channel of
the approved access point. On a board that has already run a visit, use the
session and request IDs from the `hello` reply to choose the next IDs.

```text
@01 0000000000000000 8000000000000001 00000000 hello
@01 123456789abcdef0 0000000000000001 00000001 start 020000000001 06
@01 123456789abcdef0 0000000000000002 00000001 stop
@01 123456789abcdef0 8000000000000002 00000000 status
```

See the [UART checks](../tests/README.md#uart-protocol) for the bench steps
and results.

## Capture modes

The board and the client implement capture modes behind feature bit 5. A board
without bit 5 runs every round as Beacon, and the commands above keep their
formats. The
[capture modes design](capture-modes-design.md#protocol-reservation) explains
why the mode travels only in new commands.

| Item | Rule |
| --- | --- |
| Feature bit 5 (`20`) | The board supports capture modes. A board advertises it exactly when it has a scan. One bit covers every mode. |
| `modes` | Read command, scope zero, no arguments. The OK reply appends `modes 02 00 01`: a count, then Beacon `00` and a restricted mode `01`, two hex digits each. The opt-in active build appends `modes 03 00 01 02`, which adds a second restricted mode `02`; the default build never lists `02`. |
| `mode <id>` | Optional tail at the end of `round`, only with bit 5. Without it, and for `start`, the round is Beacon. An ID the board does not list returns `bad_request`. A board without bit 5 returns `bad_request` for a `mode` tail and a `modes` read. |
| `round_status_mode` | Read command with bit 5, like `round_status_detail`. It inserts `mode <id>` after the optional `journal` and `interrupted` fields, just before `aps`. |
| Result digit `5` | `absence_confirmed`. It appears only in `round_status_mode` replies. A restricted capture mode never returns it. |

A retry of the same session with another mode, Beacon included, returns
`conflict`.

The existing round replies report a confirmed absence as `1`. Their overall
result stays `saved` only when a point reports `2`. A client with bit 5 reads
the round with `round_status_mode` and takes the point results from that command
only, because `round` and `round_stop` replies carry the older encoding.

A rejected reply, any non-`ok` code, carries no round fields: it ends at the
feature byte. The longest `round_status_mode` reply then fits the 240-byte
reply buffer.

## Board self-test and microSD status

The board exposes a self-test and a microSD probe behind feature bit 6. A board
without bit 6 answers both commands with `bad_request`. The client reads the
card after each `hello`, and runs the self-test from the Test board
screen. Both commands run outside a round: a running round or a scan answers
`busy`.

| Item | Rule |
| --- | --- |
| Feature bit 6 (`40`) | The board runs a self-test and reports the microSD mount state. |
| `card` | Read command, scope zero, no arguments. The OK reply appends `card <state>`: `1` when the microSD card is mounted, `0` when it is absent or unmountable. The probe does not write to the card. |
| `selftest` | Read command, scope zero, no arguments. The board runs four checks and the OK reply appends `selftest <sd><radio><probe><write>`, one character each: `p` pass, `f` fail, `b` blocked, `-` not run. |

The four self-test checks run in order: a microSD mount, a radio init, a short
receive probe, and a test PCAP write that the board reads back and then removes.
A failed check blocks the checks that depend on it: a failed microSD mount
reports the test PCAP write as `b`, and a failed radio init reports the receive
probe as `b`. The self-test transmits nothing and leaves no capture on the card.

Both commands mount the card inline, so their replies are slower than a plain
read. With no card, the mount on the bench Devboard fails after about 1050 ms.
The Flipper app therefore waits 3 s for a `card` reply and 4 s for a `selftest`
reply, against 900 ms for other reads. An earlier app cut the `card` read off at
900 ms. The card state then stayed unknown, the app kept the board destination,
and a card-less round went to the board and ended in `storage_error`.

The app reads the card after each `hello`. If the board answers that read
`busy`, because a scan runs or a round is running or finalizing, the app reads
the card again once a status reply shows the board idle. Start waits for that
read, so a round cannot go to a card the app has not checked. A completed self-test
replaces the card state with its microSD check: `p` marks the card present and
`f` marks it absent. The destination of the next round then follows what
**Test board** shows.

## Flipper-card capture destination

Behind feature bit 7, a round can save to the Flipper microSD instead of the
board card, so one card between the two devices still captures a round. The
board builds the sealed PCAP in RAM. The Flipper pulls it with `capture_read`,
one chunk per request, and confirms the save with `capture_ack`. The board only
replies; it never pushes capture bytes. The destination defaults to the board,
so an older app and a round with no `dest` tail are unchanged.

A board without bit 7 answers `bad_request` to a whole `start` or `round` line
that carries a `dest` tail, and no round runs. The Flipper app therefore uses
the Flipper destination only on a board that advertises bit 7 and bit 5. The
pull follows the `dest` marker of `round_status_mode`, a bit-5 read, so the app
treats a board with bit 7 and without bit 5 as a board without bit 7.

| Item | Rule |
| --- | --- |
| Feature bit 7 (`80`) | The board serves the Flipper-card capture pull and accepts the `dest` tail. |
| `dest <id>` | Optional tail on `start` and `round`, only with bit 7: `0` board, `1` Flipper, one hex digit. On `round` it composes with `mode <id>` in either order, each at most once. A duplicate tail, an unknown value, a `dest` with no point, or a `dest` on a board without bit 7 returns `bad_request`. |
| Destination retry | A retry of the current session with a different destination returns `conflict`, as a changed target or mode does. |
| Board card gate | A `dest 0` round keeps the microSD preflight behind feature bit 6. A `dest 1` round skips it, because the capture stays in RAM and the Flipper owns the card. |
| `round_status_mode` marker | On a bit-7 board, `round_status_mode` inserts `dest 1` after `mode <id>` and before `aps`, only while a Flipper-destination round is `running` or `finalizing`. A board round, a finished round, and an idle board carry no marker, and the client reads a missing marker as the board destination. A marker on every reply would cut the link of an app without bit 7 on every poll, because that app reads `aps` right after `mode` and drops its link on any other field. A reconnected Flipper reads the marker to resume the pull. The longest reply, five points with `dest 1`, still fits the 240-byte reply buffer. |
| `capture_read <offset>` | Read command with bit 7. Scope is the active session ID. The offset is four hex digits. Valid only while the round is `finalizing` with a staged Flipper capture. A wrong scope returns `unknown_session`. A scan or a running round returns `busy`. Any other refusal, such as a malformed offset or no staged capture, returns `bad_request`. |
| `capture` reply | For an offset below the capture size, the OK reply appends `capture <offset> <data>`: the four-digit offset, then up to 64 bytes as up to 128 hex digits. The longest such reply is 237 bytes with the line feed. |
| `capture_seal` reply | For an offset at or past the capture size, the OK reply appends `capture_seal <size> <crc>`, eight hex digits each: the capture size in bytes and its CRC-32. It carries no data. |
| `capture_ack <slot> <ok\|err>` | Mutation with bit 7. Scope is the active session ID. The slot is two hex digits: `00` for a single-point round, `01` to `05` for the point of a multi-point round. A wrong scope returns `unknown_session`. A slot without a staged capture, or a malformed verdict, returns `bad_request`. A retry with the same request ID replays the first reply code, as for every mutation. |
| Pull deadline | The board waits 15 s for the next valid `capture_read` and 30 s for the whole pull. When either expires, the board drops the capture and marks the point `storage_error`. The round ends in `error`, and the remaining points do not run. |

The Flipper reads from offset `0000` and advances the offset by the bytes each
`capture` reply carries. When the offset reaches the size, the reply is
`capture_seal`. The Flipper checks the size and CRC-32, publishes the file, and
sends `capture_ack`. After `ok`, the board marks the point `saved` and moves to
the next point or ends the round. After `err`, the board marks the point
`storage_error` and ends the round in `error`.

A `dest 1` round skips the board `/sd` journal, so a card-less board never
reports `journal failed` for its own card. The Flipper-side seal, its session
journal, and the cleanup after a rejected `capture_ack` or a cut-off pull are in
[T14 architecture](t14-architecture.md#flipper-app-destination-pull-and-the-seal).
