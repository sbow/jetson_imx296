# 0018. 54 MHz INCK and 2 embedded lines in the DT and driver

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

**INCK.** The IMX296's PLL settings depend on its input clock. 37.125 MHz is
often assumed for IMX296 boards, and the sensors' power-on defaults (INCKSEL
`80 0f 80 0c`, CTRL418C 0xe8) are mainline's 74.25 MHz values, which say
nothing about the crystal fitted. The vendor manual [R5] does not state it.
Two vendor sources agree on 54 MHz: Inno-Maker's legacy Raspberry Pi overlay
sets the `inck` fixed-clock to `0x337f980` [R4], and the stock RPi `imx296`
overlay their README uses also sets 54 MHz [R2].

**Embedded data.** With `embedded_metadata_height = "0"`, frames arrived at
the full rate but VI discarded every one with `err_data 16384` (bit 14,
`CAPTURE_VI_ENGINE_STATUS_EMBED_INFRINGE`); `v4l2-ctl` wrote nothing, which
looked like a dead link. Mainline says the sensor sends two lines of embedded
data [R1]; [R23] and [R24] use 2.

## Decision

- The driver writes mainline's 54 MHz values at every stream start: INCKSEL
  `b0 0f b0 0c`, CTRL418C 168. The module has its own oscillator, so the
  overlay gives Tegra no clock to drive: the sensor node has no `mclk`
  property, which `camera_common` tolerates (a NULL clock).
- The overlay declares `embedded_metadata_height = "2"`.
- Related link values: 1 lane, `pix_clk_hz` 118.8 MHz (1188 Mbps / 10 bits),
  `line_length` 1760 (HMAX 1100 x 118.8 / 74.25).

## Consequences

- Verified: the frame period is 16.6661 ms against 16.6667 ms expected
  (VMAX 1125 x HMAX 1100 / 74.25 MHz); a different crystal would be off by
  tens of percent. Both cameras capture at 60.00 fps with no errors.
- A module variant with another crystal would need other INCKSEL values;
  the driver hard-codes 54 MHz.

## Evidence

- Commits `14a2b2f` (54 MHz from the vendor DT), `ba460a2` (driver),
  `915677c` (embedded lines; 54 MHz confirmed).
- [Learnings: Sensor constants](../learnings.md#sensor-constants-and-module-identity),
  [Bring-up on hardware](../learnings.md#bring-up-on-hardware-driver--overlay),
  [I2C, from userspace](../learnings.md#i2c-from-userspace-without-a-driver)
  (power-on defaults).
- [`kernel/nv_imx296.c`](../../kernel/nv_imx296.c),
  [`dt/tegra234-p3767-camera-p3768-imx296-dual.dts`](../../dt/tegra234-p3767-camera-p3768-imx296-dual.dts),
  [innomaker_review.md](../innomaker_review.md).
- [R1], [R2], [R4], [R5], [R23], [R24]: [Resources](../../README.md#resources).
