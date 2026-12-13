# Device debugging

This runbook is for an agent that tests AirRounds on the bench: a Flipper Zero with the ESP32-S2
Wi-Fi Devboard on its GPIO header, connected to the Mac over USB. Two tools do every step:

- `tools/device/flipper.py` drives the Flipper: build, deploy, screen, buttons, log, files.
- `tools/device/flash_board.py` flashes the board over the Devboard's own USB-C port.

Both use the Python standard library only. Run them from the repository root.

## Rules that stop the work

Stop and ask the author when one of these happens. Do not work around it.

| Situation | Why |
| --- | --- |
| A network you are about to select is not in `tools/device/owned-networks.txt` | AirRounds runs only on networks the author owns. See [acceptable use](acceptable-use.md). |
| `pull` reports a BSSID that is not in the allowlist | The round captured frames of a network nobody approved. |
| A step needs BOOT, RESET, a cable or the microSD card | No GPIO reaches these. Only a person can do the step. |
| A command exits with code 2 | The setup is wrong: no port, no image, a missing tool. |

Run one command at a time. Two commands on one USB port corrupt each other. Close qFlipper and any
`screen` session on the port before you start.

## Check the connections

Run these three commands in order. Each one checks one link in the chain.

```bash
python3 tools/device/flipper.py ports
python3 tools/device/flipper.py info
python3 tools/device/flipper.py link
```

| Command | Good result | Bad result and what to do |
| --- | --- | --- |
| `ports` | One line, `/dev/cu.usbmodemflip_...` | No line: the Flipper is off or the cable carries power only. Ask the author. |
| `info` | The firmware version and `Application "AirRounds" is running` | `no application`: run `python3 tools/device/flipper.py app start`. |
| `link` | `link: OK, board answers: N replies to M requests` | See the table below. |

`link` records the Flipper log for 3 s and counts the UART requests of the app and the replies
of the board. It exits 0 when the board answers and 1 when it does not.

| `link` says | Cause | Action |
| --- | --- | --- |
| `no UART traffic` | The app is closed, or the app build has no debug log | `app start`, then `link` again. If it repeats, run `build` and `deploy --app-only`. |
| `the board answered none` | The Devboard is loose, has no power, or holds no AirRounds image | Ask the author to reseat the board. Then flash it, see [Flash the board](#flash-the-board). |
| `last code=` other than `ok` | The board answers but rejects the request | Record the log with `log` and report the reply. |

## Read the log

The app writes every UART line it sends and receives to the Flipper log at level debug:

```text
789795443 [D][AirRounds] uart tx @01 627b9756f0fa2128 bb343988e86ab3f1 00000000 round_status_mode
789795490 [D][AirRounds] uart rx !01 627b9756f0fa2128 bb343988e86ab3f1 00000000 ok 00000003 running none ...
789971593 [I][AirRounds] scan row=4 bssid=e848b848cae7 channel=13 name=1. theuglymotherfuc [owned]
```

- `uart tx` is a request from the Flipper. `uart rx` is the reply from the board.
- The field after the four header fields of a reply is the result code: `ok` or an error.
- `scan row=N` lines list the Beacons screen top to bottom after each scan. Row 0 is the top row.
  `[owned]` marks a row whose BSSID is in the allowlist.
- `round dest=...` is logged when Capture is pressed and the mode list is known: `board`,
  `flipper`, or `none` when the app refuses the round because no card can take the capture. The
  board reports the destination only in `round_status_mode` replies of a running or finalizing
  Flipper-destination round, as `dest 1`, and only on a board with the Flipper-card pull (feature
  bit 7). Any other round carries no `dest` field.

Record the log for a fixed time:

```bash
python3 tools/device/flipper.py log --seconds 30
```

The command saves every line to `artifacts/device/logs/log-<time>.txt` and prints its path. The
printout hides the status polls, which repeat every 400 ms, and any reply identical to the one
before it. Add `--all` to print every line. Add `--match TEXT` to print only lines with `TEXT`.
Read the saved file when you need the full sequence.

To see what one button does, press it with `--log`:

```bash
python3 tools/device/flipper.py press right --log 25
```

The tool sends the last key and the `log` command in one USB write, so the log starts a few
milliseconds after the key. The app handles the key in that gap. The log therefore misses the
lines the app writes at the key itself, such as the first `uart tx` request and `round dest=`, but
it holds the board's reply to that request. To catch those lines, run
`log --seconds 60` and ask the author to press the button on the Flipper.

## See the screen and press buttons

```bash
python3 tools/device/flipper.py screen
python3 tools/device/flipper.py press down down ok
python3 tools/device/flipper.py watch --stable 5 --timeout 40
```

- `screen` saves a PNG to `artifacts/device/screens/` and prints its path. Open the PNG to read it.
- `press` takes the keys `up`, `down`, `left`, `right`, `ok` and `back`, then saves a screenshot.
  `--long` makes long presses. `--no-screen` skips the screenshot.
- `watch` saves each new screen until the screen stays the same for `--stable` seconds. It prints
  the path of the last screen.

Take a screenshot and read it before every `ok` and every `right`. A key that lands on the wrong
row selects or starts the wrong thing.

## Navigate the app

The main menu lists, top to bottom: Scan area, Capture mode, Flash board hardware, Test board,
About. The cursor starts on Scan area.

| Goal | Keys | Expected screen |
| --- | --- | --- |
| Check versions | `down` four times, `ok` | About, with the app and board versions |
| Scan | `ok` on Scan area, then `watch --stable 5` | Beacons, `0/N selected` |
| Find a row | Read the `scan row=` lines of `press ok --log 12 --match "scan row"` | The row number of each network |
| Select row N | `down` N times, screenshot, `ok` | `[x]` on that row, `1/N selected` |
| Start a round | Screenshot shows only owned rows with `[x]`, then `right` | The round progress |
| Leave a screen | `back` | The screen before it |

Start the scan with the log, so you know the row of each network before you move the cursor:

```bash
python3 tools/device/flipper.py press ok --log 12 --match "scan row"
```

## Owned networks

`tools/device/owned-networks.txt` lists the BSSIDs of networks the author owns, one per line. Text
after the BSSID is a note. Lines that start with `#` are comments. Git ignores the file, so each
Mac keeps its own copy. Only the author adds a line.

```text
e8:48:b8:48:ca:e7 home router
```

Names on the screen are cut to 16 characters, and two access points can share a name. Match by
BSSID from the `scan row=` lines, never by name alone.

## Build and deploy

```bash
python3 tools/device/flipper.py build
python3 tools/device/flipper.py deploy --app-only
```

- `build` builds the Flipper app in about 30 s. `build --all` also builds the board firmware and
  the release image, which takes about 5 min.
- `deploy --app-only` closes the app, uploads the app, checks its MD5, keeps the old copy as
  `.bak` and starts the app.
- `deploy` without `--app-only` also uploads the board image and its manifest for the app flasher.

## Flash the board

1. Ask the author to connect the Devboard USB-C to the Mac, hold BOOT, tap RESET and release BOOT.
2. Run the flasher:

   ```bash
   python3 tools/device/flash_board.py
   ```

3. Check that the output ends with `Hash of data verified`.
4. Ask the author to tap RESET and to put the board back on the Flipper.
5. Run `link`, then check the board version on the About screen.

The command flashes `artifacts/release/airrounds.bin` and checks its size and MD5 against the
manifest first. Run `build --all` before it when the image is missing.

## Pull and check captures

```bash
python3 tools/device/flipper.py pull
```

`pull` downloads `/ext/apps_data/airrounds/captures/` to `artifacts/device/pull-<time>/` and checks
it. It exits 1 when any check fails. The check reads the session journal and verifies that:

- every target BSSID is in the allowlist;
- every saved PCAP exists and its size matches the journal;
- `tools/mac/check_pcap.py` accepts every PCAP;
- no PCAP lacks a journal line and no `.part` file is left;
- no journal header reports `state=error`;
- no point outcome ends in `_error`, and at least one point is `saved`.

Delete the frames when the assessment ends, on the Mac and on the Flipper:

```bash
python3 tools/device/flipper.py clean-captures --yes
```

Then delete the `artifacts/device/pull-*` folders on the Mac.

## Other file commands

| Command | What it does |
| --- | --- |
| `ls PATH` | Lists a Flipper directory |
| `get REMOTE LOCAL` | Downloads a file |
| `put LOCAL REMOTE` | Uploads a file and checks its MD5 |
| `rm PATH` | Deletes a file or an empty directory |
| `cli TEXT` | Runs one Flipper CLI command and prints its output |

## Bench handoff

Before a bench run, record the Flipper and Devboard firmware versions, the
approved access point IDs and channels, and the card details. Record whether a
client and an independent receiver are available.

Cover these cases on the bench:

- a normal capture and write;
- no client, and no access point;
- shared and distinct channels;
- a control access point outside the approved list;
- a stop, a UART loss, and a board reboot;
- an unavailable or full microSD card.

If an independent receiver is available, use it to confirm that the default
build does not transmit. Log any missing equipment and leave the checks that
need it open.

Keep the previous board image and a rollback path before you flash. The handoff
holds the build manifest, the `.bin` and `.fap`, the host results, profile and
log examples, and a separate bench report.

## Known issues

Record what you see for an open issue and report it. Do not fix an issue during a bench run.

| Symptom | What the log shows | Status |
| --- | --- | --- |
| A round without a microSD card ends in about 3 s with `SD error` and `Log failed` | `round_status` replies change from `finalizing none` to `error storage_error ... journal failed` | Fixed in T14 by the 3 s `card` read deadline; see [UART protocol](uart.md#board-self-test-and-microsd-status). The bench run of December 13, 2026 showed a card-less round with `dest 1`, the pull, `capture_ack 00 ok`, and `complete saved`. |
| The Flipper app flasher ends with `Verify mismatch` after it writes all blocks | Not logged | Open. Flash with `flash_board.py` instead. |
