# 0012. Black-level servo off; BLKLEVEL follows the gain

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

Mainline and the RPi driver leave the sensor's black-level servo
(BLKLEVELAUTO 0x01) on. [R23] reported it oscillating. Lens-capped dark
frames on our sensors (48-49 C, `imx296_dark`):

- **Servo on:** no difference up to 6 dB, but from 24 dB the black level
  wanders slowly (sd 0.17-0.43 counts at 24 dB, 1.2-1.8 at 48 dB; 5-10 counts
  peak-to-peak in 10 s at 48 dB) and under-corrects at high gain (64-frame
  means of 13 to 62 counts at 42-48 dB).
- **Servo off (0xf0):** black = 59.79 - 0.307 x (G - 1), G the linear gain,
  with fit residual below 0.05 counts up to 33 dB; both cameras agree within
  0.3 counts; steady in time.
- BLKLEVEL (0x3254) sets black one-to-one.

## Decision

The driver writes BLKLEVELAUTO 0xf0 at stream start and, with every gain,
BLKLEVEL = 60 + round(0.307 x (G - 1)) (`imx296_blklevel_for_gain` in
`kernel/imx296_timing.h`, unit-tested), under REGHOLD together with the gain.

## Consequences

- Black is 59.4-60.7 counts at every gain from 0 to 45 dB on both cameras;
  61.9 / 63.5 (CAM0 / CAM1) at 48 dB, where the linear formula slightly
  under-compensates.
- **One frame per gain change is off:** BLKLEVEL has no delay, the gain is
  delayed by GAINDLY 0x09 ([0011](0011-group-hold-and-gaindly-1-frame.md)),
  so on that frame black is off by 0.307 x (G_new - G_old) counts (under 1
  count for 0.1 dB steps; a 0 -> 48 dB jump gives one frame at 137). Writing
  BLKLEVEL a frame later was not tried. Flagging that frame is open.
- No compensation of slow thermal drift; the fit holds at 48-49 C only
  ([0015](0015-non-goal-black-level-temperature.md)).

## Evidence

- Commits `f3af2ab` (characterization and driver change), `6090ae2` (lit
  reruns with the servo-off driver).
- [Learnings: Dark frames](../learnings.md#dark-frames-imx296_dark),
  [Review of the R23/R25 findings](../learnings.md#review-of-the-r23r25-findings-on-our-hardware).
- Reports: [`dark_2026-12-20.toml`](../../data/imx296/reports/dark_2026-12-20.toml),
  [`dark_driver_2026-12-20.toml`](../../data/imx296/reports/dark_driver_2026-12-20.toml).
- [R23]: [Resources](../../README.md#resources).
