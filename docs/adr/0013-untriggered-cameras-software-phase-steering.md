# 0013. Untriggered cameras; software phase steering

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The two cameras have no trigger wiring. Free-running, each runs from its own
crystal: they drift apart by 2.27 ppm (one 120 s run), slipping a whole frame
every ~122 minutes, so within an hour two frames can be up to half a frame
(8.3 ms) apart. Hardware triggering has open problems here: the module's
trigger input (J3) must idle high, which draws about 10 mA at 3.3 V, and
whether a Jetson 40-pin GPIO can drive that is open; NVIDIA staff say the
camera path does not support sensor trigger mode [R18]; in trigger mode
frames only arrive on a trigger, which interacts with VI's capture timeout.

A VMAX change written mid-stream lengthens exactly one frame, cleanly: the
3rd frame after the writing callback grew by +15 us / +148 us for 1 / 10
lines (theory 14.815 / 148.148 us), with brightness unchanged and no VI
errors, drops or missed frames.

## Decision

Run both sensors in free-running master mode (the driver writes trigger and
strobe off at every stream start,
[0006](0006-stream-start-rewrites-every-register.md)). Hold their relative
phase in software: `PhaseLockController` (`pair.h`) decides which camera to
lengthen by how many lines, and the caller (`imx296_steer --lock`) writes
`frame_rate` for VMAX 1125 + L from that camera's next frame callback and
restores 1125 in the callback after.

## Consequences

- Held within -6..+10 us (sd 4.3 us) for 300 s, with 48 single-line
  corrections (one every 6.2 s), no drops, missed frames or VI errors; pull-in
  from -5.33 ms in 0.30 s.
- Resolution is one line (14.8 us): the locked offset is a sawtooth of about
  one line. Each correction stretches one frame by 14.8 us (0.09%).
- Frames can only be lengthened (`frame_rate` tops out at 60 fps), so the
  camera that is ahead is delayed.
- Both cameras must be streamed by one process that runs the loop.
- The XTR trigger input remains the hardware route to sub-line sync.

## Evidence

- Commits `f9245de` (drift measurement), `72a3c76` (steering and lock).
- [Learnings: Two cameras](../learnings.md#two-cameras-imx296_pair),
  [Vendor hardware](../learnings.md#vendor-hardware-from-the-inno-maker-manual-r5-see-the-review),
  [I2C, from userspace](../learnings.md#i2c-from-userspace-without-a-driver) ([R18]).
- [`src/jetson_imx296/imx296/pair.h`](../../src/jetson_imx296/imx296/pair.h),
  [`tools/imx296_steer.cc`](../../tools/imx296_steer.cc).
- Diagram: [architecture.md, D6](../architecture.md#d6-phase-lock-loop).
