# IMX296 Jetson Orin Nano Super Driver and Characterization

A driver, tests and measured characterization for two Sony IMX296LLR global
shutter monochrome cameras (Inno-Maker CAM-IMX296Mono-GS) on an NVIDIA Jetson
Orin Nano Super developer kit. JetPack ships no IMX296 driver, and documented,
working setups for this board are hard to find.

**Status (2026-12-20): bring-up.** Both sensors answer on I2C from userspace.
No kernel driver or overlay exists yet. See [`docs/install.md`](docs/install.md)
for the current working method; it is kept up to date with every change.

## Contents
- [Quick start](#quick-start)
- [Characterization](#characterization)
- [Driver API](#driver-api)
- [Layout](#layout)
- [Design invariants](#design-invariants)
- [Device learnings](#device-learnings-running-list)
- [Provenance](#provenance)
- [License](#license)

## Quick start

    ./init.sh                       # build userspace libraries and tools, run unit tests (-DGS_WITH_CUDA=OFF to skip CUDA)
    tools/imx296_i2c_probe.sh       # no driver needed: sensor identity, temperature, EEPROM on each port

Installing the driver and overlay: [`docs/install.md`](docs/install.md) (in progress).

## Characterization

Measured results go in [`data/imx296/imx296_model.toml`](data/imx296/imx296_model.toml).
Every value is tagged verified, observed, upstream or open. Planned: frame
timing and drops, two-camera offset and drift, exposure-to-host latency,
exposure and gain response, sensor noise (dark noise, photon transfer), and the
GPU path. Nothing has been measured yet beyond the identity and temperature
readings below.

## Driver API

To come: `libimx296` (V4L2 capture and controls) and the `nv_imx296` kernel
module. `kernel/imx296_timing.h` already holds the timing, exposure, gain and
temperature arithmetic that both will share; `tests/imx296_timing_test.cc`
checks it.

## Layout

| Path | Contents |
|---|---|
| `kernel/imx296_timing.h` | Integer timing math shared by the kernel driver and userspace |
| `src/core/` | `gs_core`: `BufferAllocator`, `ClockEstimator`, `ThreadSchedule`, Allan deviation (copied, see Provenance) |
| `src/cuda/` | `gs_cuda` (optional): CUDA pinned allocator, GPU frame statistics |
| `tools/imx296_i2c_probe.sh` | Userspace I2C probe of both ports (no driver) |
| `tools/gs_load.cc`, `tools/load_generator.*` | Synthetic CPU and memory load |
| `tests/` | Unit tests and the CUDA-free invariant check; run with `ctest` |
| `data/imx296/` | Measured device model |
| `docs/` | `install.md` (current working method), bring-up guides and reference notes |

## Design invariants

Inherited from the realsense repo: core and device libraries are CUDA-free.
CUDA code lives only in `src/cuda/` (`gs_cuda`), which depends on `gs_core`
only. CMake walks the link graph of every library in `GS_CUDA_FREE_LIBRARIES`
at configure time, and `tests/check_cuda_free.sh` checks sources and symbols.
`-DGS_WITH_CUDA=OFF` must build every CUDA-free library and tool.

## Device learnings (running list)

Append entries as they are learned; correct or strike old ones rather than
deleting them silently. Tags: **[verified]** observed on our hardware and
cross-checked; **[observed]** seen on our hardware, not yet explained or
repeated; **[upstream]** from mainline `drivers/media/i2c/imx296.c` or vendor
documents, not yet tested here; **[open]** an unanswered question.

Hardware: Jetson Orin Nano Engineering Reference Developer Kit Super (P3768
carrier, P3767-0005 module), L4T R39.2.2, kernel 6.8.12-1029-tegra (OOT
modules), two CAM-IMX296Mono-GS on CAM0 and CAM1, no trigger wiring.

### Board and device tree
- **[verified 2026-12-20]** No camera overlay is applied on a stock install:
  `cam_i2cmux` is absent from the live device tree. The camera I2C bus is
  `cam_i2c` = `i2c@3180000` = `/dev/i2c-2`.
- **[verified 2026-12-20]** NVIDIA's stock dual-camera overlay
  (`tegra234-p3767-camera-p3768-imx219-dual.dtbo`) puts CAM0 on
  `cam_i2cmux/i2c@0`, `serial_b`, `port-index 1`, and CAM1 on `i2c@1`,
  `serial_c`, `port-index 2`. The mux is `i2c-mux-gpio` on AON GPIO PCC.07
  (gpiochip1 line 19). Reset/enable lines are PJ.04 (gpiochip0 line 62) for CAM0
  and PAG.04 (line 160) for CAM1. The header name is "Jetson 22pin CSI
  Connector", and the compatible list includes the `-super` board strings.
- **[verified 2026-12-20]** The starter overlay in
  `docs/jetson_IMX296_bringup_guide.md` does not match this carrier. It uses
  `serial_a`/`port-index 0`, a different reset GPIO, "24pin" and no `-super`
  compatibles. Don't use it as is.
- **[verified 2026-12-20]** The register stub `docs/imx296_mode_tbls.h` has
  wrong addresses. VMAX is 24-bit at 0x3010 and HMAX is 16-bit at 0x3014
  (mainline); the stub writes VMAX to 0x300A-0x300C and HMAX to 0x3010-0x3011.
- **[verified 2026-12-20]** The kernel headers and NVIDIA OOT headers needed to
  build a tegracam sensor module are installed by JetPack:
  `/usr/src/linux-headers-6.8.12-1029-tegra-ubuntu24.04_aarch64` and
  `/usr/src/nvidia/nvidia-public` (`media/tegracam_core.h`, `Module.symvers`).

### I2C, from userspace without a driver
- **[verified 2026-12-20]** The sensor answers at `0x1a` with no driver and no
  overlay, as user `jetson` in groups `i2c` and `gpio`. CTRL00 (0x3000) reads
  0x01 (standby). SENSOR_INFO (0x3148) reads 0xca00 = IMX296LL (mono), as
  mainline expects. The sensor must leave standby before SENSOR_INFO can be read.
- **[observed 2026-12-20]** The camera GPIO lines are unclaimed inputs that
  read 1 (pulled high) on a stock boot. The sensor answers whether the enable
  lines are driven high or low, so on these modules they may not gate power or
  XCLR.
- **[observed 2026-12-20] Problem:** the I2C mux does not seem to isolate the
  ports. A value written to BLKLEVEL (0x3254) with the mux at 0 reads back
  with the mux at 1, and with PJ.01 held low as the stock overlay does. The
  identity and temperature readings are also identical on both ports. Either
  only one sensor is reachable, or both sensors share the bus and every write
  reaches both. **[open]** Find out which with a physical test (one camera
  unplugged).
- **[observed 2026-12-20]** All four EEPROM pages (0x50-0x53, FT24C08A) read
  0xff: blank, so the modules carry no calibration data.
- **[observed 2026-12-20]** An unknown device answers at `0x37` and reads
  zeros. **[open]** Find out what it is: an Inno-Maker trigger/strobe
  controller, or something on the carrier.
- **[observed 2026-12-20]** Temperature (TMDOUT 0x301e, latched with 0x301d)
  read 31-33 C, then 38.1 C after repeated standby exits. Plausible for room
  and board temperature, which supports the mainline formula
  T = 246.312 - 0.304 x TMDOUT.

### Sensor constants (to be measured)
- **[upstream]** Line time is HMAX periods of an internal 74.25 MHz clock,
  whatever the INCK crystal. HMAX 1100 gives 14.815 us per line. VMAX >= height
  + 30, so the fastest full frame is 60.38 fps, and exactly 60 fps is VMAX 1125.
  Exposure is (VMAX - SHS1) lines + 14.26 us. Gain is 0..480 in 0.1 dB steps.
- **[upstream 2026-12-20]** INCK is **54 MHz** on the Inno-Maker modules,
  not the 37.125 MHz in `docs/jetson_IMX296_bringup_guide.md`. Two vendor
  sources agree. Inno-Maker's own Raspberry Pi overlay
  (`FAQ/Old_Manual/.../vc_mipi_imx296.dtbo` in
  [INNO-MAKER/cam-imx296raw-trigger](https://github.com/INNO-MAKER/cam-imx296raw-trigger))
  sets the `inck` fixed-clock to `0x337f980` = 54,000,000 Hz. Their current
  README uses the stock Raspberry Pi `dtoverlay=imx296`, which also sets
  54 MHz. The vendor manual and docs never state it. Mainline INCKSEL for
  54 MHz: `{0xb0, 0x0f, 0xb0, 0x0c}`, CTRL418C 168. **[open]** Confirm it from
  the crystal marking, or from the frame rate once capture works.
- **[upstream 2026-12-20]** The same vendor overlay uses 1 data lane at a link
  frequency of 1,188,000,000 Hz (`0x46cf7100`), matching mainline's nominal
  1188 Mb/s.
- **[open]** The vendor tools don't mention the device at `0x37`. Their old
  overlay lists an "inno,imx296-i2c" (ATSHA204) at `0x64`, which does not
  answer here.
- **[upstream 2026-12-20]** `0x37` is on the camera module, not the carrier.
  The vendor manual's `i2cdetect` of a Pi 5 camera bus, where each port has its
  own bus, shows it next to the sensor and EEPROM. It is undocumented. Full
  vendor review: [`docs/innomaker_review.md`](docs/innomaker_review.md).

### Vendor hardware (from the Inno-Maker manual, see the review)
- **[upstream 2026-12-20]** **External trigger (J3) must idle high.** TRIG+
  drives an optocoupler LED (200 Ω on board). Its output follows TRIG+ without
  inversion and has a 10 kΩ pull-down. Exposure = low pulse width + 14.26 us,
  and the frame rate follows the pulse rate. Left unconnected, the trigger
  input is held low. Idle-high draws about 10 mA at 3.3 V. **[open]** Can a
  Jetson 40-pin GPIO drive that?
- **[verified 2026-12-20]** The vendor `imx296_trigger` binary (disassembled)
  writes 0x300A=1, 0x3000=1, 0x3000=0, 0x300B=TRIGEN, 0x30AE=LOWLAGTRG,
  0x300A=0. In mainline names: XMSTA stop, standby toggle, TRIGEN, fast
  trigger, XMSTA start. It uses `I2C_SLAVE_FORCE`, writing past any bound
  driver. The comments in `i2c.py` mislabel 0x300A as "register hold".
- **[upstream 2026-12-20]** On the Pi, trigger and strobe registers written
  from userspace only stick because `dtoverlay=imx296,always-on` keeps the
  sensor powered. A tegracam driver power-cycles the sensor and rewrites it at
  stream-on, so **trigger and strobe have to be driver controls**.
- **[upstream 2026-12-20]** Strobe (J2) is an open-collector optocoupler
  output, 50 mA maximum. Its registers match mainline: CTRLTOUT 0x3026=0x0F,
  CTRLTRIG 0x3029=0x21, PULSE1/2 0x306D/0x3079, and UP/DN in lines (vendor
  default 0 to 300 lines). With a 3.3 V pull-up into a Jetson GPIO it gives
  kernel-timestamped frame timing for each camera, a planned characterization
  tool. **[open]** The PULSE reference point is undocumented.
- **[upstream 2026-12-20]** J1 pin 11 is CAM_IO0 "Power Enable" and pin 12 is
  CAM_IO1 "LED". The connector carries 2 data lanes, but the sensor uses 1.
- **[upstream 2026-12-20]** Lens: M12, 2.8 mm, F2.2, about 148° diagonal, TV
  distortion < −17%. **There is no IR-cut filter on the mono version.**
  Calibrate with a wide-angle or fisheye model.

## Provenance

`src/core/*`, `src/cuda/*`, `tools/load_generator.*`, `tools/gs_load.cc`
(was `rs_load.cc`), `tests/clock_sync_test.cc`, `tests/allan_test.cc`,
`tests/cuda_selftest.cc` and `tests/check_cuda_free.sh` are copied from the
author's realsense repo at commit `5c032ee` (MIT). The namespace is renamed from
`realsense` to `gscam` and the `rs_` prefixes to `gs_`. Each file says so in
its header.

Register values and timing constants come from mainline Linux
`drivers/media/i2c/imx296.c` (Laurent Pinchart, GPL-2.0). Vendor documents are
linked, not copied: see `docs/cam_imx296mono_jetson_guide.md`.

## License

MIT for everything except the kernel module sources under `kernel/`, which are
GPL-2.0 because they derive from GPL kernel code. `kernel/imx296_timing.h` is
dual-licensed GPL-2.0 OR MIT so that userspace can use it.
