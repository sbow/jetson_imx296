# 0015. Non-goal: black-level compensation for temperature or cold start

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

With the black-level servo off, the driver compensates black with
BLKLEVEL = 60 + round(0.307 x (G - 1))
([0012](0012-black-level-servo-off.md)). That fit was measured at the
sensors' warm operating temperature, 48-49 C, after an hour of streaming. Its
temperature dependence is not measured. After a fresh boot the sensors were
already at 44.8 C (CAM0) and 45.1 C (CAM1) when the first stream started,
about one minute after boot, and reached 46.9 C within the next few minutes.

## Decision

Do not measure the compensation at other temperatures, add
temperature-dependent compensation, or tune it for the first minutes after
power-on. The open cold-start check is dropped. Reasons:

- **The cold period is short:** about one minute after a fresh boot the
  sensors are at 45 C.
- **The target application will not see it:** a robot is unlikely to be
  operating within the first minute after power-on; if it is, a short
  settling wait before relying on absolute black is enough.
- **It matters little in practice:** the error is an offset of a fraction
  of a count at low gain; at high gain it can be removed with a dark
  reference or by subtracting black per frame, without a driver change.

## Consequences

- Absolute black may be slightly off during warm-up and at temperatures
  far from 48-49 C; the size of that error is unknown.
- Users who need absolute black at high gain must take a dark reference or
  subtract black per frame.
- Revisit if the cameras are used in a cold environment or immediately
  after power-on.

## Evidence

- Commit `cde11f1`.
- [README: Optimizing black level for temperature or cold start](../../README.md#non-goals).
- [Learnings: Dark frames](../learnings.md#dark-frames-imx296_dark)
  (cold start item).
