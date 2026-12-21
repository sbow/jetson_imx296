# 0006. Stream start rewrites every register; idle is standby

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

- The modules are powered permanently. The enable lines PH.06 (CAM0) and
  PAC.00 (CAM1), the DT `reset-gpios`, neither power nor reset the sensors: a
  BLKLEVEL marker survived both held low for 2 s. The pads are configured to
  drive, so the module itself ignores the line; the 3.3 V camera supply is
  not switched [R16].
- So no reset returns the sensor to defaults, and registers persist across
  driver unload and reload, and across writes from userspace tools.
- tegracam calls control setters only while the sensor is powered and does
  not replay them at stream start [R19]; a value set between streams would
  never reach the sensor.
- On the Pi, trigger and strobe registers written from userspace stick only
  because the sensor stays on; a tegracam driver rewrites at stream-on.

## Decision

`set_mode()` (called at every stream start) puts the sensor in standby and
writes every register the driver depends on: mainline's init table, full
array with no binning or flips, HMAX, the 54 MHz INCKSEL and CTRL418C
([0018](0018-54-mhz-inck-and-2-embedded-lines.md)), GTTABLENUM, GAINDLY
([0011](0011-group-hold-and-gaindly-1-frame.md)), BLKLEVELAUTO
([0012](0012-black-level-servo-off.md)), PGCTRL, and trigger and strobe off
(CTRL0B, LOWLAGTRG, CTRLTOUT, CTRLTRIG, PULSE1, PULSE2). It then reads the
current frame rate, exposure and gain from the control handler and writes
them. `power_off` and `stop_streaming` write XMSTA and STANDBY; the reset
GPIO is still driven for modules that honour it.

## Consequences

- Each stream starts from a known state whatever ran before (another driver
  version, `tools/sensor_i2c.h` writes, the vendor trigger tool).
- Values set while not streaming take effect at the next stream start, so
  the "set value-1 then value" workaround of [R23]/[R25] is not needed.
- Registers written over `/dev/i2c-N` while streaming (as the
  characterization tools do) are overwritten at the next start.
- Trigger and strobe, if ever used, must become driver controls.

## Evidence

- Commits `b0cfbbf` (enable-line findings, "write every register at
  stream-on; idle is standby"), `ba460a2` (driver).
- [Learnings: I2C, from userspace](../learnings.md#i2c-from-userspace-without-a-driver),
  [NVIDIA camera framework](../learnings.md#nvidia-camera-framework-tegracam-for-the-driver),
  [Vendor hardware](../learnings.md#vendor-hardware-from-the-inno-maker-manual-r5-see-the-review).
- [`kernel/nv_imx296.c`](../../kernel/nv_imx296.c) (`imx296_set_mode`).
- [R16], [R19], [R23], [R25]: [Resources](../../README.md#resources).
