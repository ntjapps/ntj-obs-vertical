# ntj-obs-vertical — Agent Instructions

OBS Studio plugin (C++17, libobs and OBS's C frontend interface, no Qt): a vertical canvas and streaming to several destinations at very low cost. Behaviour and build: `README.md`. Design and the cost budget: `docs/design.md`.

## Rules

- **The cost budget in `docs/design.md` comes first.** Nothing runs while nothing is sent; one encoder for the vertical picture whatever the number of destinations; frames stay on the GPU. Tests check it.
- Stream keys never go into the log, an error text, a scene collection or a test file.
- Do not copy code from other plugins (Aitum Vertical, Aitum Multistream and others are GPL): write it from the OBS API.
- Logic that needs no libobs stays free of it, so that the unit tests run without OBS.
- Never commit OBS binaries. Downloads go to `.cache/`, results to `dist/`; both are git-ignored.
- Build and test only with `./build.sh` (capped containers). It must pass before every commit.
- This repository is public (GPL-2.0-or-later). Keep private names, e-mail addresses, server paths, host names and keys out of every file and of the history.

## Git

- `main` is the default branch; work goes on branches off `dev` and is merged into `dev`. Promote to `main` only when the owner asks.
- Every GitHub Actions workflow is `workflow_dispatch` (or `workflow_call`) only, because CI minutes cost money.
