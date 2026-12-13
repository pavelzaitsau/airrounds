# AirRounds

## Scope and acceptable use

AirRounds is a personal, defensive Wi-Fi security tool for the author's
personal research. It is a research-only project by default. The author runs it
only on networks the author owns or has written permission to test. It is free
software under GPL-3.0-only. The research-only scope is the author's statement
of purpose, not a restriction on the license. The default build is receive-only
and adds no transmit, deauthentication, or decryption path. A separate, opt-in
build adds the active mode, which transmits a targeted deauthentication frame
under [active operation](docs/acceptable-use.md#active-operation); it derives no
key.
Before you change behaviour or documentation, read
[acceptable use](docs/acceptable-use.md) and keep your change within its scope
and limits.

## Restricted files

The files below hold the sensitive security core of AirRounds. Do not
open, read, edit, quote, or grep for them unless the user asks for them in the
current session. Possession of the repository is not consent, and the consent
does not carry to a later session. Without that consent, work from
[acceptable use](docs/acceptable-use.md) and tell the user that the detail lives
in a restricted file they can open.

A search for `deauth`, `eapol`, `pmkid`, `handshake`, or `crack` surfaces the same
detail across files and needs the same consent.

For Claude Code, the `.claude/hooks/restrict-handshake.js` PreToolUse hook lists
the exact files and enforces this: it denies any read, edit, or search of them
unless the author sets `AIRROUNDS_ALLOW_CRITICAL=1` for the session, which grants
the explicit per-session consent this section requires. Other agents follow this
section. When you add a file to `firmware/active/` or `tests/active/`, or one
named for a technique above, add it to that hook's list.

## Git branch names

Before creating or renaming a Git branch, read and follow the
[branch-names skill](.agents/skills/branch-names/SKILL.md).

Use the task type as the prefix in `<type>/[<ticket-id>-]<slug>`.
Examples include `feat/add-pcap-validator`, `fix/handle-short-writes`, and
`build/code-quality`. Do not use the `codex/` prefix in this repository.
