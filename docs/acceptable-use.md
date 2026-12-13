# AirRounds acceptable use and licensing

AirRounds is a personal, defensive Wi-Fi security tool for the author's own
research. It is a research-only project by default. Its author uses it to assess
the security of networks the author owns or has written permission to test. The
author also measures the risk that attacker-class tools pose to those networks.
AirRounds is free software under GPL-3.0-only. The research-only scope is the
author's statement of purpose, not a condition on the license, as
[Intended operator](#intended-operator) explains. This document is the single
source of truth for who may run AirRounds, where, and under which limits. Every
other document defers to it.

The sensitive detail of the restricted capture modes lives in the restricted
[handshake and deauthentication](handshake-and-deauth.md) document. That document
is for the author, and agents read it only with the author's explicit consent in
the current session.

In this document, the author is the copyright holder that [NOTICE](../NOTICE)
names. The operator is whoever runs a session: the author, or anyone else
outside the intended use.

AirRounds is free software under the GNU General Public License, version 3.0
only (`GPL-3.0-only`), the same license as the Flipper Zero firmware and SDK. The
full license text is in [LICENSE](../LICENSE), and the third-party components and
their licenses are in [NOTICE](../NOTICE). The [Licensing](#licensing) section
states what the license requires of a distributor.

Read this before you build, flash, or run AirRounds. The operator carries full
responsibility for every session.

## Purpose

AirRounds listens passively around the access points the operator chose. The
round result on the Flipper and the session journal answer defensive questions
about the operator's own networks:

- Which frames do the operator's own access points expose to a passive listener.
- How much an attacker with similar hardware could collect without transmitting.
- Whether the operator's own access points behave as the operator expects.

AirRounds is a measurement tool for the operator's own perimeter. It is not a
product, a service, or a tool for use against networks the operator does not own
or control.

## Saved frames

The firmware writes the frames a round accepts to the microSD card of the
Devboard, as a PCAP file next to a session journal. When the Devboard card is
absent, the Flipper app can pull each sealed PCAP over UART instead, as
[T14](t14.md) describes. The app
writes it with its own session journal to `captures/` in the app's data folder
on the Flipper microSD. This is how the device works. It is not a permission to
keep frames.

The rules below and in [Data handling](#data-handling) apply to both cards in
the same way.

- This policy does not explicitly permit keeping frames for later analysis.
- This policy does not prohibit keeping frames temporarily for a limited use
  within one assessment of an own or permitted network.
- Delete the frames when that assessment ends. See
  [Data handling](#data-handling).

The project provides no tool or instruction for post-processing saved frames,
and does not encourage any. The Mac tool `tools/mac/check_pcap.py` checks a
transferred capture. It verifies the file structure and the receipt. With
`--bssid`, it confirms that the file holds a beacon from that access point and
reports its SSID.
The restricted-mode capture checks, and what they read, are in the restricted
[handshake and deauthentication](handshake-and-deauth.md#saved-handshake-frames)
document. Decryption and key derivation stay prohibited; see
[Prohibited use](#prohibited-use).

## Capture modes in scope

The shipped capture modes are Beacon and a restricted capture mode. The capture-mode contract lets
the author add more advanced modes later, each under the same four limits below.
See the [capture modes design](capture-modes-design.md#admission-checklist) for
the contract and the admission checklist a new mode must pass.

The restricted capture mode's detail, and its sensitivity, are in the restricted
[handshake and deauthentication](handshake-and-deauth.md#handshake-capture-eapol-m1m4)
document.

The restricted capture modes are in scope only under all four limits below. The
same limits bind every passive mode. The active mode transmits and is governed by
the [active operation](#active-operation) section, which adds its own limits.

| Limit | Rule |
| --- | --- |
| Own or permitted networks | The mode captures only the round's approved access points, one to five BSSIDs, which the operator owns or has written permission to test. |
| Research use | The capture is a test-only artefact for a security assessment. |
| Receive-only | In the passive build the radio stays in `WIFI_MODE_NULL`, and the firmware has no transmit call. The active mode is the single exception; see [active operation](#active-operation). |
| No decryption | A mode decrypts nothing and derives no key or passphrase. It saves only the raw frame bytes it receives. |

A passive mode captures only when a client joins on its own. It never
forces a reconnect, because the passive build never transmits. The active mode
forces the reconnect; see [active operation](#active-operation). No mode recovers a
password, and the project provides nothing that does.

## Intended operator

The author is the intended operator. The author runs AirRounds for personal
research only, on a network the author owns or holds written, time-bounded
permission from its owner to test. Anyone else who runs AirRounds does so outside
its intended use. The same rules then bind them. They carry full responsibility
for every session. This policy provides for the author's own research only. It
does not offer AirRounds as a product, a service, or a paid assessment, and the
author supports no such use. The GPL-3.0 license permits these uses; this policy
is the author's statement of purpose, not a condition on the license. See
[Licensing](#licensing).

The repository grants no permission to any third party to run AirRounds against
any network. Possession of the source or a built image is not authorization.

This policy states how AirRounds may be used. It does not add conditions to the
license. The law and the network owner's permission bind the operator
independently of the license.

## Authorized perimeter

AirRounds runs only inside a restricted, authorized perimeter: networks the
operator owns, or networks whose owner has given the operator written permission
to test, for the duration of that permission.

| Target | Allowed |
| --- | --- |
| A network the operator owns | Yes |
| A network whose owner gave written, time-bounded permission | Yes, within that scope |
| Any other network | No |

The operator confirms every approved access point is in scope before every
round. During a Beacon capture, the firmware drops frames from any BSSID other
than the access point it is visiting. Every new mode must do the same before it
is admitted. That filter is a scope aid, not a legal boundary. The operator
chooses the access points, so the operator owns the decision that they are in
scope.

### Scan

A scan helps the operator find their own access points. During a bounded scan,
the radio receives every management frame in range, including frames from
networks and devices the operator does not own. The firmware keeps only beacons
for the scan list and discards every other frame. The Flipper shows up to 16
networks by name.

- A scan writes no capture. Nothing from a scan reaches the Devboard microSD
  card, and the Flipper app keeps the scan list in memory only.
- A scan is a selection step only. Use it to find and select an own or permitted
  access point, and for nothing else.
- Do not select, record, or note a network from the scan list that is outside
  the authorized perimeter.

## Prohibited use

The following are prohibited without exception. They hold even where the code or
the hardware would technically allow them.

- Running AirRounds against a network the operator does not own or is not
  permitted in writing to test. This is the strictest rule, and nothing
  overrides it.
- Transmitting any frame, except the targeted unicast frame the
  active mode sends in the separate opt-in build under
  [active operation](#active-operation). That frame hits only the targeted client.
  A beacon frame, a probe frame, and a broadcast transmit stay
  prohibited in every build. The passive build adds no transmit path.
- Decrypting captured traffic, or deriving a key or passphrase
  from a capture. This includes an offline guess of the passphrase.
- Capturing to collect another person's credentials, traffic content, or
  location, or to track a device or a person.
- Moving a capture to a device or service the operator does not control. See
  [Data handling](#data-handling).

## Technical safeguards

Each safeguard below backs a line in the policy. Each claim names the source
that proves it, so a reviewer can check the claim against the code. These
safeguards describe the default passive build. The active build's transmit
confinement has its own safeguards in [active operation](#active-operation).

| Safeguard | Claim | Evidence |
| --- | --- | --- |
| Receive-only radio | The radio starts in `WIFI_MODE_NULL` with a promiscuous receive callback. The source adds no transmit path. | `PassiveVisit::openRadio` in `firmware/esp32/airrounds_uart/passive_visit.h`; [T9 security assurance gap](t9.md#security-assurance-gap) |
| No transmit call | The firmware source holds no frame-transmit call such as `esp_wifi_80211_tx`. | A search of `firmware/esp32/` finds none; [capture modes design, Invariants](capture-modes-design.md#invariants) |
| Build gate | A host test fails the build when `firmware/esp32/**` contains a transmit call or a non-`WIFI_MODE_NULL` radio mode, through an allowlist of the radio calls the firmware uses. | `tests/mac/test_receive_only.py` |
| Declared frame types only | The receive filter and the PCAP writer pass only the frame types a mode declares. | `PassiveVisit::receiveFilter` in `passive_visit.h`; `writePcapRecords` in `firmware/esp32/storage/pcap_record.h` |
| Data writer gate | A second, independent check keyed off the declared data type requires every data record to carry the declared data ethertype, so a parser defect in the mode cannot save another data frame. | `containsEapolEthertype` in `firmware/esp32/storage/pcap_record.h` |
| Beacon writer gate | A second, independent check keyed off the declared management type requires every management record to be a broadcast beacon, so a parser defect in a mode cannot save another management frame, such as a transmitted frame. | `isBroadcastBeacon` in `firmware/esp32/storage/pcap_record.h` |
| Visited access point only | Beacon and the restricted modes drop every frame whose BSSID is not the access point they are visiting. | `PassiveSession::receive` in `firmware/esp32/session/passive_session.h`; the restricted mode's receive filter, in the restricted [handshake and deauthentication](handshake-and-deauth.md) document; [admission checklist](capture-modes-design.md#admission-checklist) for new modes |
| Scan writes no capture | A scan keeps beacons for the scan list and never mounts the microSD card. | `PassiveVisit::startScan`, `pollScan`, and `finishScan` in `passive_visit.h` |

## Known limits

The no-transmission property rests on the source and a source-level build gate
today, not on radio measurement. State the limits plainly, and do not overclaim.

- The independent RF measurement that would confirm radio silence on the bench is
  deferred. Until it runs, the no-transmission property rests on the source and
  the build gate, not on a measurement. See
  [T9 security assurance gap](t9.md#security-assurance-gap).
- The build gate reads the source, not the built image. It fails on an unreviewed
  radio call, but a transmit path through a call outside its allowlist namespaces
  would need a reviewer to catch it. See `tests/mac/test_receive_only.py`.
- The access point filter is a scope aid, not an enforced legal boundary. The
  operator selects the access points, so the operator is accountable for the
  choice.
- A capture holds the raw frames it accepts. A beacon capture holds broadcast
  beacon data. A restricted-mode capture also holds client MAC addresses and
  key-derived values that allow an offline guess of the passphrase. Treat every
  capture as sensitive. See [Data handling](#data-handling).

## Active operation

The active mode is the one part of AirRounds that transmits, in a separate opt-in
build. The shipped default build has no active mode and no transmit path. The
full behaviour of the active mode is restricted.

The full active-mode policy is in the restricted
[handshake and deauthentication](handshake-and-deauth.md#active-operation)
document: its transmit limits, the operator attestation, the legal and regulatory
exposure, the transmit-confinement safeguards, and the reuse note. The author
reads that document with explicit consent.

## Data handling

A capture can identify devices and, through them, people. Handle it as sensitive
data.

- Keep captures only on the Devboard microSD card, on the Flipper microSD card
  under `captures/` in the app's data folder, and on devices the operator
  controls, such as the operator's Mac. Do not upload a capture to a service or
  share it with anyone else.
- Keep captures only until the assessment they belong to ends, then delete them
  from both cards. On the Flipper card, delete the session journals in
  `captures/` with them.
- Do not use a capture to identify, track, or profile a device or a person.

## Operator responsibility

The operator carries full responsibility for every session: the choice of
target, the legal basis for the test, the handling of the captured data, and
compliance with the law that applies to them. The
[disclaimer](../README.md#disclaimer) in the README applies to AirRounds and
every use of it.

Follow all applicable laws on interception, privacy, and radio emission.

When the law and this policy disagree, the stricter rule wins.

## Licensing

AirRounds is released under the GNU General Public License, version 3.0 only
(`GPL-3.0-only`), the same license as the Flipper Zero firmware and SDK. The
license lets anyone use, study, modify, and share it, including for commercial
purposes. A distributed derivative work stays under GPL-3.0-only and ships its
complete source. This use policy is narrower than the license: it provides for
the author's own research and grants no one authorization to test any network.
The policy does not add conditions to the license.

This document is not legal advice. For a commercially important decision, have a
lawyer confirm it.

| File | Owns |
| --- | --- |
| [LICENSE](../LICENSE) | The full GPL-3.0-only license text |
| [NOTICE](../NOTICE) | Every third-party or separately licensed component, its source, its license, and the full license text or the path of a tracked copy |
| [CONTRIBUTING](../CONTRIBUTING.md) | The license under which the project accepts contributions |
| This document | The use policy and the scope the author built the tool for |

Keep the license text and the copyright notices with every copy you distribute.

### What the license covers

GPL-3.0-only applies to the original AirRounds code. It does not override the
license of a component listed in [NOTICE](../NOTICE). Each such component keeps
its own license.

GPL-3.0 is a strong copyleft license. A work that combines with AirRounds code
and is distributed must be licensed under GPL-3.0-only as a whole, and its
complete source must be available.

The copyright holder can still offer AirRounds under other terms later, such as a
commercial or a different open-source license. To keep that option, external
contributions come in under MIT-0; see [CONTRIBUTING](../CONTRIBUTING.md). An
MIT-0 contribution can be relicensed; a GPL-3.0 contribution could not.

GPL-3.0-only is an OSI-approved open-source license.

### Distribution

The author distributes source code only and publishes no built Flipper app
(`.fap`) or firmware image (`.bin`). The author builds both for personal use.

A build links platform code under other licenses: the Flipper Zero firmware SDK
(GPL-3.0-only), Arduino-ESP32 (LGPL-2.1), and ESP-IDF (Apache-2.0). Each is
compatible with GPL-3.0-only, so a built image can be distributed as a whole
under GPL-3.0-only. The source repository does not contain that platform code.
Anyone who distributes a built image also provides its complete corresponding
source, as GPL-3.0 requires.

### Adding third-party code

The rules in this section apply to code built into the firmware, the Flipper
app, the Mac tools, or the tests. The development skills under `.agents/skills/`
are separate tooling with their own licenses, listed in [NOTICE](../NOTICE), and
are never combined with AirRounds code.

AirRounds can take third-party code under any GPL-3.0-compatible license, such as
MIT, BSD, Apache-2.0, LGPL, or GPL-3.0 itself.

Prefer a permissive license (MIT, BSD, Apache-2.0). Permissive code can be
relicensed with the rest of AirRounds later; copyleft code (GPL, LGPL) cannot.
Adding copyleft code gives up the author's option to relicense AirRounds under
other terms, so add it only as a deliberate decision recorded in the pull
request.

When you add permissive third-party code, do all of the following in the same
change:

1. Add an entry to [NOTICE](../NOTICE) with the component, its source, its
   license, and the full license text or the path of a tracked copy.
1. Keep the upstream copyright line and license text in the copied files.
   Removing them breaks the upstream license condition.
1. Mark each copied file with an SPDX identifier, as the next section shows.
1. For Apache-2.0 code, mark every file you change as changed, and copy the
   attributions from the upstream `NOTICE` file, if it has one, into
   [NOTICE](../NOTICE).

A file that mixes upstream code with original AirRounds code is a mixed-license
file. The upstream lines keep their license. Your new lines are under
GPL-3.0-only. Marking such a file with the upstream license alone mislabels the
license of your additions.

### SPDX identifiers

Add an SPDX identifier to every new source file. Existing source files carry no
identifier yet; the root [LICENSE](../LICENSE) covers them.

| File | Identifier |
| --- | --- |
| Original AirRounds code | `SPDX-License-Identifier: GPL-3.0-only` |
| Unmodified third-party code | The upstream identifier, for example `SPDX-License-Identifier: MIT`, with the upstream copyright line |
| Third-party code with AirRounds changes | Both identifiers, for example `SPDX-License-Identifier: MIT AND GPL-3.0-only`, with the upstream copyright line and a header that says which lines are under which license |
