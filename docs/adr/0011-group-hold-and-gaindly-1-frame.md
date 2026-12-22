# 0011. Group hold plus GAINDLY 0x09 for atomic gain and exposure

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

Measured with `imx296_expgain` (written from frame n's callback, 57 fps):

- Exposure (VMAX/SHS1, already written under REGHOLD) lands on frame n+2
  when the write starts by about 16.37 ms after frame n's timestamp, n+3
  from about 16.43 ms; callbacks run at that edge, so about half and half.
- Gain alone lands on n+1 with mainline's GAINDLY 0x08 (immediate), n+2 with
  0x09 (latched a frame later, as in the RPi production driver and [R23]).
- With the original driver, gain was a separate I2C write about 1 ms after
  the exposure write, outside REGHOLD. Gain +6 dB with exposure halved (no
  level change expected) gave a frame at +93% or -50% in about half the
  trials, with 0x08 and 0x09 alike.
- No change ever split a frame.

## Decision

- The driver implements tegracam's group hold: `set_group_hold` sets
  REGHOLD and holds it across all control writes until released; timing and
  gain writes take their own hold only outside a group hold.
- The driver writes GAINDLY 0x09 at stream start, so gain lands with the
  exposure.
- `Imx296Camera::SetControls` with more than one field sets `group_hold`,
  writes frame rate, exposure, gain, and releases it.

## Consequences

- Gain and exposure written together land on the same frame: 0 of 24
  trials off by more than 0.1% on either camera; `ctest -L hw` checks it.
- Latency stays n+2 or n+3 depending on write time; code that needs a fixed
  latency should write later in the frame or tag frames by level.
- Separate `SetControl` calls can still land a frame apart.
- BLKLEVEL, written with the gain, has no delay and lands one frame early
  ([0012](0012-black-level-servo-off.md)).

## Evidence

- Commit `3b38edc`.
- [Learnings: Exposure, gain and control timing](../learnings.md#exposure-gain-and-control-timing-imx296_expgain),
  [Review of the R23/R25 findings](../learnings.md#review-of-the-r23r25-findings-on-our-hardware).
- [`kernel/nv_imx296.c`](../../kernel/nv_imx296.c),
  [`src/jetson_imx296/imx296/camera.cc`](../../src/jetson_imx296/imx296/camera.cc).
- Diagram: [architecture.md, D5](../architecture.md#d5-control-timing).
