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

The reviewer raised five points against source commit `912fb90`. Release 0.4.1
resolves all five, and the catalog manifest on the fork branch pins that
release.

| Review point | Status |
| --- | --- |
| Screenshots are black-and-white placeholders, not 512x256 qFlipper orange | Resolved: the five files are qFlipper captures, 512x256, orange `(254, 138, 44)` on black |
| `short_description` differs from `fap_description` | Resolved: neither manifest has `short_description`, so the bundler takes `fap_description` |
| Empty placeholder menu entries `Flash board hardware` and `Test board` | Implemented: the flash flow and the board self-test. `flipper/docs/README.md` describes both and where the flash image comes from |
| `PolyForm Noncommercial` license is not accepted | Resolved: the project is `GPL-3.0-only`, in `LICENSE` and the README |
| README note that the project is not offered for use by anyone else | Resolved: README, `AGENTS.md`, and `docs/acceptable-use.md` state the research-only scope as the author's purpose, not a license condition |

## Known issues

- `Flash board hardware` shows **No image** until the release files are on the
  Flipper microSD card. `Test board` shows **Not supported** on board
  firmware without the self-test. The reviewer may read both as placeholders
  again, so the pull request reply explains them.
- The 0.4 manifest failed the catalog bundler: `flipper/docs/README.md` used
  inline code, which the catalog rejects. Release 0.4.1 removes it.
  `tests/mac/test_catalog_manifest.py` now runs the catalog's Markdown,
  `short_description`, and screenshot rules in `make check`.

## Resubmission steps

1. Run `make check`. `tests/mac/test_catalog_manifest.py` fails on any Markdown
   element the catalog rejects and on a screenshot that is not a qFlipper
   capture.
2. Commit and push the source to `https://github.com/pavelzaitsau/airrounds`,
   then pin `commit_sha` in `flipper/manifest.yml` to the pushed commit.
3. Copy `flipper/manifest.yml` to `applications/GPIO/airrounds/manifest.yml` on
   the fork branch.
4. In the catalog checkout, run
   `python3 tools/bundle.py --nolint applications/GPIO/airrounds/manifest.yml bundle.zip`
   with the packages from `tools/requirements.txt`. The bundler clones the pinned
   commit and builds it, so it catches what the unit test cannot.
5. Push the fork branch and reply on the pull request. Say what each point
   changed, and that `Flash board hardware` needs the release image and
   `Test board` needs a Devboard with AirRounds firmware.
