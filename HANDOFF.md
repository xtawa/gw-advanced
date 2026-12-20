# GW-Advanced Session Handoff Guide

> Use this document to resume work losslessly in a new session or on a different model without re-scanning `upstream/` or raw firmware dumps.

## Read First (Minimum Context Set)
1. [`PROJECT_INDEX.md`](PROJECT_INDEX.md) — Reference repos, reuse matrix, GW4 vs Watch Ultra / W920 vs W1000 diffs.
2. [`ARCHITECTURE.md`](ARCHITECTURE.md) — SM-L705F PIT, Boot v4 / Recovery v2 layout, dynamic partitions, recovery architecture.
3. [`FINDINGS.md`](FINDINGS.md) — Verified static evidence from `L705FXXS3BZF4` firmware & BakaSU root boot diff.
4. [`DECISIONS.md`](DECISIONS.md) — Key ADRs (offline `libsepol`, ADB key auth, pure-Python Boot v2 tool, dual AVB output).
5. [`TASKS.md`](TASKS.md) & [`TEST_RESULTS.md`](TEST_RESULTS.md) — Current milestone progress & verification matrix.
6. [`RISKS.md`](RISKS.md) — Active technical blockers and `[Pending-Device]` items (notably R-01 AVB/SVB & R-03 DEFEX).

## Active Branch & Layout
- Repository: `https://github.com/xtawa/gw-advanced`
- Development branch: `feat/sm-l705f-wifi-recovery`
- Read-only upstream archives: `upstream/`, `kernel-branches/` (NEVER modify)
- Google Drive root ID: `14hPkqU7SISpnqX1oLJb0epPMMrz2fyZC`
  - Stock `recovery.img` ID: `1dXl2pXFvdZrhL_GEmwqQcrFYgAXFJCul` (117,440,512 B)
  - Stock `boot.img` ID: `19sWGweDBzboBpN1IHHNhJW77-uE4lu-D` (67,108,864 B)
  - Colab analysis reports folder ID: `16jXh6Yw0NoblUxBPBW2Yjuqp_-2aD9CA`
  - **NEVER download, print, or commit `artifacts/signing/gw-avb-rsa4096.pem` to git.**

## Current Status
- Milestone **V0.0** complete; actively progressing through **V0.1 → V0.9**.
