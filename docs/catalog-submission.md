# AirRounds catalog submission

This document tracks the Flipper Apps Catalog submission
([flipper-application-catalog PR #1433](https://github.com/flipperdevices/flipper-application-catalog/pull/1433))
and the review items that are still open. The reviewer requested changes on the
submission; this file records what the source fixed and what remains.

The catalog reads its own copy of the manifest,
`applications/GPIO/airrounds/manifest.yml` on the fork branch
`pavelzaitsau/airrounds_0.2`. A fix in `flipper/manifest.yml` reaches the
catalog only after that copy changes too.

## Review status

The reviewer raised five points against source commit `912fb90`. The source
resolves four of them. The catalog manifest and the screenshots stay open.

| Review point | Status |
| --- | --- |
| Screenshots are black-and-white placeholders, not 512x256 qFlipper orange | Open, see [Known issues](#known-issues) |
| `short_description` differs from `fap_description` | Resolved in `flipper/manifest.yml`, which has no `short_description`. Open in the catalog manifest, see [Known issues](#known-issues) |
| Empty placeholder menu entries `Flash board hardware` and `Test board` | Implemented: the flash flow and the board self-test. `flipper/docs/README.md` now describes both and where the flash image comes from |
| `PolyForm Noncommercial` license is not accepted | Resolved: the project is `GPL-3.0-only`, in `LICENSE` and the README |
| README note that the project is not offered for use by anyone else | Resolved: README, `AGENTS.md`, and `docs/acceptable-use.md` state the research-only scope as the author's purpose, not a license condition |

## Known issues

- The five catalog screenshots (`flipper/screenshots/01-menu.png` through
  `05-about.png`) are 512x256 but black and white. The catalog requires qFlipper
  orange `(254, 138, 44)` on black, taken with qFlipper's built-in screenshot
  button. This needs the Flipper Zero with a flashed AirRounds build, so it is
  deferred until a device run. Until then the submission cannot merge.
- The catalog manifest is stale. It still carries the mismatched
  `short_description`, an inline description, `commit_sha` `912fb90`, and a
  changelog that ends at 0.2, while `fap_version` is 0.3. It changes only after
  the source fixes are pushed, because `commit_sha` names the pushed commit.
- `Flash board hardware` shows **No image** until the release files are on the
  Flipper microSD card, and `Test board` shows **Not supported** on board
  firmware without the self-test. The reviewer may read both as placeholders
  again, so the pull request reply explains them.

## Resubmission steps

Run these once a device is available.

1. Flash the current build to the Flipper Zero and open AirRounds.
2. Capture the five screens with qFlipper's screenshot button, 512x256 each, and
   replace the files under `flipper/screenshots/`.
3. Commit and push the source to `https://github.com/pavelzaitsau/airrounds`.
4. In the catalog manifest, drop `short_description`, set `description` to
   `"@docs/README.md"`, copy the changelog from `flipper/manifest.yml`, and set
   `commit_sha` to the pushed commit.
5. Push the fork branch and reply on the pull request. Say what each point
   changed, and that `Flash board hardware` needs the release image and
   `Test board` needs a Devboard with AirRounds firmware.
