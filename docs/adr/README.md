# Architecture Decision Records

An ADR records one design decision: the situation that forced it, what was
decided, what it costs, and the evidence behind it. They use the Nygard
format. The facts behind them live in
[`docs/learnings.md`](../learnings.md) (dated, tagged findings) and in the
code; an ADR says what we chose because of those facts. Diagrams of the
resulting system are in [`docs/architecture.md`](../architecture.md).

## Adding an ADR

1. Copy the template below to `NNNN-kebab-case-title.md`, with the next free
   number.
2. Keep it focused on one decision (roughly 150-350 words). Cite commits by
   short hash, learnings by section link (`../learnings.md#section-anchor`),
   and sources by `[Rn]` with a link to
   [Resources](../../README.md#resources). Only state what the repo, a
   measurement or a cited source supports.
3. Add a row to the index below.
4. Never rewrite an accepted ADR's decision. To change it, write a new ADR
   and set the old one's status to `Superseded by [NNNN](NNNN-title.md)`.

### Template

```markdown
# NNNN. Title

- **Status:** Proposed | Accepted | Superseded by [NNNN](NNNN-title.md)
- **Date:** YYYY-MM-DD (when the decision was made)

## Context

The forces at play: facts, measurements, constraints.

## Decision

What we do.

## Consequences

What follows, good and bad: costs, limitations, follow-up work.

## Evidence

Commits, learnings sections, code, reports, [Rn] references.
```

## Index

| No. | Title | Status | Date |
|---|---|---|---|
| [0001](0001-plug-into-tegra-camera-via-tegracam.md) | Plug into NVIDIA's tegra-camera.ko via tegracam; do not replace it | Accepted | 2026-12-20 |
| [0002](0002-declare-mono-as-raw10-bayer-rggb.md) | Declare mono data as RAW10 Bayer RGGB (RG10) | Accepted | 2026-12-20 |
| [0003](0003-conftest-stand-in-checked-before-build.md) | Stand-in conftest.h, checked before every build | Accepted | 2026-12-20 |
| [0004](0004-separate-imx296-boot-entry.md) | Separate imx296 extlinux boot entry; primary untouched; exact --remove; --default recommended | Accepted | 2026-12-20 |
| [0005](0005-dkms-autoinstall-off-boot-rebuild.md) | DKMS with AUTOINSTALL off; rebuild at boot by a fingerprinting service | Accepted | 2026-12-21 |
| [0006](0006-stream-start-rewrites-every-register.md) | Stream start rewrites every register; idle is standby | Accepted | 2026-12-20 |
| [0007](0007-hand-out-raw-frames.md) | Hand out raw frames; conversion in the first consumer | Accepted | 2026-12-20 |
| [0008](0008-userptr-into-host-memory.md) | USERPTR into cached or pinned host memory, not MMAP or DMABUF | Accepted | 2026-12-20 |
| [0009](0009-cuda-free-core-libraries.md) | CUDA-free core and device libraries, enforced at configure time | Accepted | 2026-12-20 |
| [0010](0010-find-cameras-by-name-and-mux-port.md) | Find cameras by name and mux port, never by /dev/videoN | Accepted | 2026-12-20 |
| [0011](0011-group-hold-and-gaindly-1-frame.md) | Group hold plus GAINDLY 0x09 for atomic gain and exposure | Accepted | 2026-12-20 |
| [0012](0012-black-level-servo-off.md) | Black-level servo off; BLKLEVEL follows the gain | Accepted | 2026-12-20 |
| [0013](0013-untriggered-cameras-software-phase-steering.md) | Untriggered cameras; software phase steering | Accepted | 2026-12-20 |
| [0014](0014-copy-realsense-code-with-attribution.md) | Copy realsense code with attribution instead of a submodule | Accepted | 2026-12-20 |
| [0015](0015-non-goal-black-level-temperature.md) | Non-goal: black-level compensation for temperature or cold start | Accepted | 2026-12-20 |
| [0016](0016-licensing-split.md) | Licensing split: GPL-2.0 kernel side, MIT elsewhere, dual-licensed shared headers | Accepted | 2026-12-20 |
| [0017](0017-vendor-documents-linked-sources-tiered.md) | Vendor documents are linked, not redistributed; secondary sources tiered | Accepted | 2026-12-20 |
| [0018](0018-54-mhz-inck-and-2-embedded-lines.md) | 54 MHz INCK and 2 embedded lines in the DT and driver | Accepted | 2026-12-20 |
