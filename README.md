# IMX296 Mono (IMX296LLR) Jetson Orin Nano Super Driver and Characterization

A driver, tests and measured characterization for two Sony IMX296LLR global
shutter monochrome cameras (Inno-Maker CAM-IMX296Mono-GS) on an NVIDIA Jetson
Orin Nano Super developer kit. JetPack ships no IMX296 driver, and documented,
working setups for this board are hard to find.

**Status (2026-12-20): both cameras capture.** The kernel driver
(`kernel/nv_imx296.c`), the dual-camera overlay and the install script work on
hardware: each camera streams 1456x1088 RAW10 at 60.00 fps, alone or both at
once, with no dropped frames. The userspace library `libimx296` (discovery,
capture, controls, timestamps, zero-copy CUDA) and its tools and tests work
on both cameras. Characterization is next. See [`docs/install.md`](docs/install.md) for the current working
method; it is kept up to date with every change.

## Contents
- [Quick start](#quick-start)
- [Characterization](#characterization)
- [Driver API](#driver-api)
- [Layout](#layout)
- [Design invariants](#design-invariants)
- [Device learnings](#device-learnings-running-list)
- [Provenance](#provenance)
- [Resources](#resources)
- [License](#license)

## Quick start

    ./init.sh                       # build userspace libraries and tools, run unit tests (-DGS_WITH_CUDA=OFF to skip CUDA)
    tools/imx296_i2c_probe.sh       # no driver needed: sensor identity, temperature, EEPROM on each port

    sudo apt install dkms           # builds the module, and rebuilds it at boot after kernel/JetPack updates
    dt/build.sh                     # build the overlay
    sudo setup/install.sh --default # install them, add an "imx296" boot entry and make it the default ("primary" untouched, still in the menu)

    # after booting the imx296 entry:
    build/imx296_info               # cameras, ports, nodes, format, controls
    build/imx296_stream --seconds 10 --save frames   # rate, jitter, drops, latency; saves PGMs
    build/imx296_pair --seconds 120 # drift and offset between the two cameras
    build/imx296_steer --lock --seconds 60   # phase-lock the two cameras (within ~one line, 14.8 us)
    build/imx296_expgain --report expgain.toml   # exposure, gain, control latency (still, lit scene; ~10 min)
    build/imx296_dark --report dark.toml         # black level, noise, dark current, hot pixels (lens capped; ~12 min)
    ctest --test-dir build -L hw --output-on-failure # hardware smoke test, both cameras

Read [`docs/install.md`](docs/install.md) before installing: it explains each
step, how to pick the boot entry, how to capture, and how to roll back.

## Characterization

Measured results go in [`data/imx296/imx296_model.toml`](data/imx296/imx296_model.toml).
Every value is tagged verified, observed, upstream or open.

| Topic | State | Tool |
|---|---|---|
| Frame timing, drops, timestamp meaning | measured: 60.001 fps, 0.36 us jitter, no drops; timestamp = start of frame | `imx296_stream`, `ctest -L hw` |
| Two-camera offset and drift | measured: 2.27 ppm drift, slips a frame every ~122 min | `imx296_pair` |
| Two-camera phase lock (no trigger wiring) | works: held within -6..+10 us for 300 s | `imx296_steer --lock` |
| GPU path | measured: zero copy, 0.25 ms RAW10 kernel per frame | `imx296_stream --cuda` |
| Latency under host load | first numbers: p99 16.4 ms idle, 19-22 ms loaded | `imx296_stream --load` |
| Exposure-to-host latency (LED stimulus) | planned | |
| Exposure and gain response, control latency | measured: exposure linear (residual 0.24 counts), gain within 0.1 dB to 30 dB, new settings land 2-3 frames after the write, gain and exposure on the same frame | `imx296_expgain`, `ctest -L hw` |
| Black level | measured (lens capped); driver now holds black at 59.4-60.7 counts from 0 to 45 dB (servo off, BLKLEVEL follows the gain); one frame off per gain change; cold-start dependence not measured (warm-up takes about a minute; non-goal) | `imx296_dark`, `--driver-check` |
| Exposure offset | estimated: about 9.5 / 12 us (CAM0 / CAM1, +-1-2 us) from the 24 dB fits, below mainline's 14.26 us; open: needs black measured in the same session | `imx296_expgain` |
| Dark noise, DSNU, dark current, hot pixels | measured: read noise 0.43 counts at 0 dB, 0.163-0.171 counts x gain from 24 dB (about half of it row-correlated); DSNU 0.05 x gain; dark current < 1 count/s; ~20 offset-defect pixels | `imx296_dark` |
| Photon transfer (conversion gain, full well, PRNU) | planned: needs a uniform lit target | |

## Driver API

`libimx296` (`src/imx296/`, CUDA-free) on top of the `nv_imx296` kernel
driver and NVIDIA's VI:

```cpp
#include "imx296/camera.h"
#include "imx296/pixel.h"
namespace im = gscam::imx296;

std::string err;
auto cam = im::Imx296Camera::OpenPort(0, &err);   // CAM0 (J20); found by name, not /dev/videoN
im::StreamConfig cfg;
cfg.controls.exposure_us = 5000;                  // also .gain (0.1 dB), .frame_rate (fps)
cfg.on_frame = [](const im::Frame& f) {
  // f.data: f.height rows, f.stride_bytes apart; each pixel a 16-bit word,
  // sensor value im::Raw10(word) = word >> 6 (0..1023). Valid only here.
  // f.timestamp: start of frame on CLOCK_MONOTONIC (steady_clock).
};
cam->StartStreaming(cfg);
...
cam->StopStreaming();   // cam->stats(): frames, dropped, missed, error_frames, stalls
```

- **Discovery** (`discovery.h`): `FindCameras()` returns each camera's port
  (CAM0/CAM1, from the I2C mux channel), video and subdev nodes.
- **Frames are handed out raw.** Conversion is optional and belongs in the
  first consumer: `UnpackRaw10` / `ToGray8` on the CPU (one pass, ~0.4 ms per
  frame), or a shift inside the first CUDA kernel (`GpuFrameStats::ComputeRaw10`
  is the example, ~0.25 ms). The raw word is also a correctly scaled 16-bit
  image (1023 -> 65535), so many consumers need no conversion.
- **Buffers** are V4L2 USERPTR in cached host memory by default. Pass
  `gscam::cuda::CudaPinnedAllocator` as `StreamConfig::allocator` and the GPU
  reads each frame in place via `allocator->DevicePointer(frame.data)`.
- **Controls** by their v4l2-ctl names: `SetControl("exposure", 5000)`,
  `SetControls(...)`, `GetControls()`, `ListControls()`. Values set while not
  streaming are written to the sensor at stream start. While streaming, a
  change written from frame n's callback reaches frame n+2 or n+3 (see
  "Exposure, gain and control timing"). `SetControls` with several fields
  writes them inside the driver's group hold, so they land on the same
  frame; separate `SetControl` calls can land a frame apart.
- **Black level** is 60 counts (59.4-60.7) at every gain up to 45 dB: the
  driver turns the sensor's black-level servo off and raises BLKLEVEL with
  the gain. On the frame before a gain change lands, black is off by the
  change in compensation (under 1 count for small steps; see "Dark frames").
- **Health**: `dropped` (sequence gaps), `missed` (frames VI skipped without
  a sequence gap, found from timestamp gaps), `error_frames` (flagged by VI,
  never delivered) and `stalls`.

`kernel/imx296_timing.h` holds the timing, exposure, gain, black-level
compensation and temperature arithmetic; `tests/imx296_timing_test.cc` checks it.

- **Two cameras** (`pair.h`): `FramePairer` matches the two cameras'
  frames by timestamp online (use `Frame::counter_ns`); `UnwrapOffsets`
  and `FitLine` turn the offsets into a drift measurement.
  `PhaseLockController` decides which camera to slow by how many lines to
  hold the offset at a target; the caller writes `frame_rate` for VMAX
  1125 + L in that camera's next frame callback and restores 60 fps in the
  callback after (see `tools/imx296_steer.cc`).

Tools: `imx296_info` (cameras and controls), `imx296_stream` (rate, period
jitter, drops, latency, `--save`, `--cuda`, `--rt`, `--load`, `--report`
TOML), `imx296_pair` (each camera's period, offset and drift between the
cameras, start offsets over `--restarts`, `--csv`, `--report`),
`imx296_steer` (`--probe`: response to a one-frame VMAX change; `--lock`:
phase-lock the two cameras), `imx296_expgain` (exposure linearity, gain
steps, black level and which frame a control change lands on; `--report`,
`--csv`, `--latency-only`, `--verbose`), `imx296_dark` (lens capped:
black level per gain with the auto servo on and off, temporal noise and its
row part, DSNU, dark current, hot pixels; `--report`, `--csv`,
`--verbose` lists the worst pixels; `--driver-check`: the driver's black
level per gain and on gain steps). Tests:
`imx296_pixel_test`, `imx296_discovery_test` and `imx296_pair_test` (no
hardware), `imx296_hw_test` (`ctest -L hw`; skips when no camera is
present).

## Layout

| Path | Contents |
|---|---|
| `kernel/nv_imx296.c`, `imx296_mode_tbls.h`, `Makefile` | tegracam sensor driver `nv_imx296.ko` (GPL-2.0) |
| `kernel/imx296_timing.h` | Integer timing math shared by the kernel driver and userspace |
| `kernel/dkms.conf`, `dkms-prebuild.sh` | DKMS package; the pre-build check skips kernels that no longer match `conftest.h` |
| `src/core/` | `gs_core`: `BufferAllocator`, `ClockEstimator`, `ThreadSchedule`, Allan deviation (copied, see Provenance) |
| `src/imx296/` | `libimx296`: discovery, capture and controls (`camera.h`), pixel layout and conversions (`pixel.h`), two-camera pairing (`pair.h`) |
| `src/cuda/` | `gs_cuda` (optional): CUDA pinned allocator, GPU frame statistics (8-bit and IMX296 RAW10) |
| `dt/` | Device-tree overlay source for both cameras, `build.sh` |
| `setup/install.sh` | Installs the module (DKMS) and overlay, adds or removes the `imx296` boot entry |
| `setup/nv_imx296-dkms-sync`, `nv_imx296-dkms.service` | Rebuilds and loads the module at boot after kernel or JetPack updates |
| `tools/imx296_i2c_probe.sh` | Userspace I2C probe of both ports (no driver) |
| `tools/imx296_capture_debug.sh` | Capture with NVIDIA's RTCPU/VI trace on, saved with `dmesg` (root) |
| `tools/imx296_info.cc`, `tools/imx296_stream.cc`, `tools/imx296_pair.cc`, `tools/imx296_steer.cc`, `tools/imx296_expgain.cc`, `tools/imx296_dark.cc` | Camera and control listing; streaming measurements; two-camera timing; phase steering and lock; exposure, gain and control latency; dark frames |
| `tools/sensor_i2c.h` | Sensor register reads and writes over `/dev/i2c-N` while streaming, for registers the driver has no control for |
| `tools/gs_load.cc`, `tools/load_generator.*` | Synthetic CPU and memory load |
| `tests/` | Unit tests and the CUDA-free invariant check (`ctest -LE hw`); hardware smoke test (`ctest -L hw`) |
| `data/imx296/` | Measured device model; `registers/` power-on register dumps; `reports/` tool reports behind it |
| `kernel/include/nvidia/conftest.h` | Stand-in for NVIDIA's generated header, needed to build a tegracam module (see learnings) |
| `docs/` | `install.md` (current working method), `innomaker_review.md` (review of the vendor material) |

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
repeated; **[upstream]** from mainline Linux [R1], vendor documents [R4][R5] or
other published sources, not yet tested here; **[open]** an unanswered
question. `[Rn]` cites an entry in [Resources](#resources).

Hardware: Jetson Orin Nano Engineering Reference Developer Kit Super (P3768
carrier, P3767-0005 module), L4T R39.2.2, kernel 6.8.12-1029-tegra (OOT
modules), two CAM-IMX296Mono-GS on CAM0 and CAM1, no trigger wiring.

### Board and device tree
- **[verified 2026-12-20]** No camera overlay is applied on a stock install:
  `cam_i2cmux` is absent from the live device tree. The camera I2C bus is
  `cam_i2c` = `i2c@3180000` = `/dev/i2c-2`.
- **[verified 2026-12-20]** NVIDIA's stock dual-camera overlay
  (`tegra234-p3767-camera-p3768-imx219-dual.dtbo` [R8]) puts CAM0 on
  `cam_i2cmux/i2c@0`, `serial_b`, `port-index 1`, and CAM1 on `i2c@1` [R13],
  `serial_c`, `port-index 2`. The mux is `i2c-mux-gpio` with select
  `<&gpio_aon 0x13>` = **PCC.03** (gpiochip1 line 15). The reset/enable lines
  are `<&gpio 0x3e>` = **PH.06** (gpiochip0 line 49) for CAM0 and `<&gpio 0xa0>`
  = **PAC.00** (line 138) for CAM1. It also hogs `<&gpio 0x3b>` = PH.03 (line
  46) low. The header name is "Jetson 22pin CSI Connector", and the compatible
  list includes the `-super` board strings. (Corrected 2026-12-20: the line
  names first written here were wrong; see the next entry.)
- **[verified 2026-12-20] Device-tree GPIO numbers are not libgpiod line
  offsets on Tegra234.** DT numbers are port×8+pin (`TEGRA234_MAIN_GPIO`/
  `TEGRA234_AON_GPIO` in `dt-bindings/gpio/tegra234-gpio.h` [R10]). Line offsets are
  packed, skipping pins that don't exist, so DT 0x13 is PCC.03 = line 15, not
  line 19 (which is PCC.07). Look lines up by name (`gpiofind PCC.03`), never by
  reusing a DT number. Our first probes made exactly this mistake and drove
  PCC.07, PJ.04 and PAG.04 instead: all unused inputs, briefly set as outputs,
  then returned to inputs.
- **[upstream 2026-12-20]** The carrier routes the module's camera I2C
  through a mux to camera connectors J20 (CAM0) and J21 (CAM1) [R7]. Forum and
  third-party reports agree that the select is AON GPIO CC.3 and that the dev
  kit drives it low by default [R11][R12].
- **[upstream 2026-12-20]** Register addresses (mainline [R1]): VMAX is 24-bit
  at 0x3010 and HMAX is 16-bit at 0x3014. Overlays copied from 2-lane sensors
  fail on this 1-lane sensor, so `num_lanes` and `bus-width` must be 1
  everywhere.
- **[verified 2026-12-20]** The kernel headers and NVIDIA OOT headers needed to
  build a tegracam sensor module are installed by JetPack [R9]:
  `/usr/src/linux-headers-6.8.12-1029-tegra-ubuntu24.04_aarch64` and
  `/usr/src/nvidia/nvidia-public` (`media/tegracam_core.h`, `Module.symvers`).
- **[verified 2026-12-20] A tegracam module needs a stand-in `nvidia/conftest.h`.**
  NVIDIA's `camera_common.h` and `mc_common.h` include it, but it is generated
  during NVIDIA's build and not shipped. Only two macros are used, and both
  change struct layouts shared with NVIDIA's prebuilt `tegra-camera.ko`, so a
  wrong value compiles fine and corrupts memory at runtime:
  - `NV_TEGRA_PMC_IO_PAD_POWER_ENABLE_PRESENT` must be **defined**. NVIDIA's
    header tags it "Linux v7.0", but this 6.8 kernel already has the new PMC
    API, and `tegra-camera.ko` imports `devm_tegra_pmc_get`.
  - `NV_V4L2_ASYNC_CONNECTION_STRUCT_PRESENT` must be defined (Linux >= 6.5).

  With `kernel/include/nvidia/conftest.h`, a test module calling
  `tegracam_device_register` builds, links (depends: `tegra-camera`) and
  matches the running kernel's vermagic. Re-check both macros after every
  JetPack update.
- **[verified 2026-12-20]** Module signing is enabled (`CONFIG_MODULE_SIG=y`)
  but not enforced (`MODULE_SIG_FORCE` unset), so an unsigned module loads
  (it taints the kernel). `CONFIG_I2C_MUX_GPIO=y` is built in, and the
  mainline `CONFIG_VIDEO_IMX296` is not built.
- **[verified 2026-12-20] Boot device tree:** `extlinux.conf` has no `FDT` or
  `OVERLAYS` line, so UEFI supplies the device tree. The symbols a camera
  overlay patches are present: `cam_i2c`, `gpio`, `gpio_aon`. The camera I2C
  bus runs at 400 kHz. `jetson-io` needs root (read/write on `/boot`).

### NVIDIA camera framework (tegracam), for the driver
- **[verified 2026-12-20] NVIDIA's camera framework has no mono pixel
  format; NVIDIA's supported route for mono sensors is to declare them as
  Bayer.** Checked at every layer:
  - R39.2.2 binary: `tegra-camera.ko` (which holds the sensor, camera_common
    and VI code) contains the Bayer fourccs (`RG10` x3, `BA10`, `RG12`) and
    YUV ones, and **no** `Y10 `, `GREY`, `Y12 `, `Y16 ` or `Y10B`. Its
    device-tree format strings are `bayer_*`, `rgb_rgb88824`, `yuv_*`,
    `RAW10` and `RAW16` only.
  - `rel-38` source [R19]: `extract_pixel_format` (sensor_common.c),
    `camera_common_color_fmts` and `vi5_formats.h` have no Y/GREY entries.
  - NVIDIA staff on the forums: "we've enable monochrome sensor support with
    bayer formats" [R21]; for a mono IMX296, "The mode_type is correct if it's
    Bayer sensor" [R20]. The CCCC demosaic override they also give
    (`/var/nvidia/nvcam/settings/camera_overrides.isp`) only matters for
    Argus/ISP, which this project does not use. Users who patched in Y10/GREY
    (camera_common.c, sensor_common.c, vi5_formats.h, which means rebuilding
    NVIDIA's `tegra-camera.ko`) hit "Unsupported pixel format" / "Could not
    initialize sensor properties", and none of those threads reports success
    [R22]; staff also note v4l2src has no Y10.
  - The community IMX296 port for this dev kit [R23] uses the same
    declaration (`bayer`/`rggb`, RG10) and the same link values as our overlay
    (`serial_b` with `lane_polarity 6`, 1 lane, `pix_clk_hz 118800000`,
    `line_length 1760`, `mclk_khz 54000`); it was tested only with the colour
    IMX296LQ.

  So the overlay declares RAW10 Bayer RGGB. On the CSI link a mono sensor
  sends the same RAW10 data type, so the pixels are unchanged; userspace
  treats the "RG10" frames as mono. Patching a Y10 format in would mean
  replacing NVIDIA's prebuilt `tegra-camera.ko`, which is not worth the risk
  for a label.
- **[upstream 2026-12-20] tegracam calls a driver's control setters only while
  the sensor is powered, and does not replay them at stream start** [R19]
  (`tegracam_set_ctrls` returns early when powered off; `v4l2sd_stream` calls
  `set_mode` then `start_streaming`). A value set between streams would never
  reach the sensor. `nv_imx296` reads the current gain, exposure and frame rate
  from the control handler in `set_mode` and writes them itself.
- **[verified 2026-12-20] R39 changed the camera power-rail structs to GPIO
  descriptors.** The installed `camera_common.h` has `pwdn_gpiod`/`reset_gpiod`
  where `rel-38` has integer GPIO numbers, so `rel-38` driver sources do not
  build unchanged; `nv_imx296` uses `devm_gpiod_get_optional(dev, "reset")`.
  The shipped `nv_imx219.ko` imports `gpiod_get`, consistent with this.
- **[verified 2026-12-20]** `camera_common_s_power` always calls
  `camera_common_mclk_enable`, which is harmless with no `mclk` property
  (`clk_set_rate` and `clk_prepare_enable` accept a NULL clock). The module
  has its own oscillator, so the overlay gives Tegra no clock to drive.
- **[upstream 2026-12-20]** The Raspberry Pi overlay for this module [R2]
  uses `clock-noncontinuous` and one data lane, so ours sets
  `discontinuous_clk = "yes"`, `num_lanes = "1"`, and `bus-width = <1>` on the
  NVCSI and VI endpoints. (The unfinished port [R24] uses "no"; "yes" works
  here, see the bring-up section.) `pix_clk_hz` = 1188 Mbps / 10 bits = 118.8 MHz, and
  `line_length` = HMAX 1100 x 118.8 MHz / 74.25 MHz = 1760.
- **[observed 2026-12-20]** NVIDIA's dual IMX219 overlay sets
  `lane_polarity = "6"` on CAM0 only. That is a property of the carrier's
  routing, so our overlay keeps it.
- **[verified 2026-12-20]** Our overlay applies cleanly with `fdtoverlay` to
  both `/boot/dtb/kernel_tegra234-p3768-0000+p3767-0005-nv-super.dtb` and the
  live tree, and the merged result differs from NVIDIA's dual IMX219 overlay
  only in the sensor nodes, lane count and lens node. It boots (see the
  bring-up section below).

- **[verified 2026-12-20] `tegra-camera.ko` is NVIDIA's whole camera capture
  stack, not just a helper library.** It holds the VI capture driver (which
  hands capture requests to the camera RTCPU firmware via `capture-ivc` and
  `tegra-camera-rtcpu`), the NVCSI setup, the V4L2 video devices and media
  graph, videobuf2 buffers, and the tegracam/camera_common sensor framework.
  It is loaded on a stock boot (used by `nvhost_vi5`, `nvhost_nvcsi`,
  `nvhost_isp5`). Mainline Linux has no alternative for Orin:
  `drivers/staging/media/tegra-video` supports only Tegra20 and Tegra210, and
  `CONFIG_VIDEO_TEGRA` is not set in this kernel.
- **[upstream 2026-12-20] The sensor driver must be tegracam/camera_common
  based.** NVIDIA's VI channel code calls `to_camera_common_data()` on the
  sensor subdev and reads its device-tree mode properties (lanes, pixel
  clock, format) from `sensor_props` (`vi/channel.c` [R19]). A plain
  mainline-style V4L2 sensor driver would not provide them.
- **[upstream 2026-12-20] Frame timestamps are the hardware start-of-frame
  time** reported by the capture firmware (`vb2 timestamp = sof_timestamp`
  in `vi/vi5_fops.c` [R19]); EOF is traced too. Verified on hardware, with
  the clock base corrected, under "libimx296 on hardware" below. The VI
  device has an "Override capture timeout ms" control, relevant for trigger
  mode, where frames only arrive on a trigger.

### Bring-up on hardware (driver + overlay)
- **[verified 2026-12-20] Both sensors probe and capture.** `dmesg` shows
  `found IMX296LL (SENSOR_INFO 0xca00, ~41 C)` for `10-001a` (CAM0, mux
  channel 0) and `9-001a` (CAM1, channel 1). 1456x1088 RAW10 streams at
  60.00 fps from each camera, and from both at once, with no sequence gaps.
  Over 600 frames the period was 16.6661 ms with 0.35 us standard deviation
  (VI hardware timestamps): the module's crystal runs fast against the
  Jetson clock. (This first estimate, from timestamps printed to the
  microsecond, said about 36 ppm; the fit over 7200 frames under "Two
  cameras" below gives 30.4 ppm.) CAM0's `lane_polarity = "6"` and
  `discontinuous_clk = "yes"` work as declared.
- **[verified 2026-12-20] The IMX296 sends 2 lines of embedded data, and the
  overlay must declare them** (`embedded_metadata_height = "2"`). With "0",
  frames arrive at the full rate but every one is discarded with
  `corr_err: ... err_data 16384`: bit 14,
  `CAPTURE_VI_ENGINE_STATUS_EMBED_INFRINGE`, "embedded data received when not
  expected" (`camrtc-capture.h`). `v4l2-ctl` then writes nothing, which looks
  like a dead link. Mainline says the same ("two lines of embedded data (DT
  0x12)") [R1], and the community Jetson ports [R23] and [R24] both use 2.
- **[verified 2026-12-20] tegracam starts gain, exposure and frame rate at
  their minimum, not the device-tree default.** It creates the controls with
  value 0 and then calls `v4l2_ctrl_modify_range()`, which clamps the value
  into range without resetting it (`tegracam_init_ctrl_ranges_by_mode` in
  [R19]). Here that meant exposure 29 us at 1 fps. `nv_imx296` now sets
  each control to its default at probe; the sensor is off then, so tegracam
  only stores the value.
- **[verified 2026-12-20] VI drops the end of unaligned rows silently.** With
  the default stride of 2912 bytes (1456 x 2, not a multiple of 64) the last
  16 pixels (32 bytes) of every odd row are 0, and the frame is not flagged.
  Setting the VI control `preferred_stride=2944` (64-byte aligned) gives
  complete frames. Capture code must set it.
- **[verified 2026-12-20] Pixel layout in the `RG10` buffer:** a 16-bit
  little-endian word with the 10-bit value in the top bits and the low 6 bits
  repeating its top 6 bits, `word = (v << 6) | (v >> 4)` (checked on every
  pixel of a frame from each camera). Recover the value with `word >> 6`. The
  dark level reads about 60, matching BLKLEVEL 0x3c.
- **[observed 2026-12-20] `/dev/videoN` numbers are not stable.** On one boot
  the IMX296 nodes were video0/video1 and the D455 video2-7; on the next,
  CAM0 was video2 and CAM1 video5. Find the nodes by name
  (`vi-output, nv_imx296 10-001a`). Programs that open the RealSense by a
  fixed number break while the `imx296` entry is booted.
- **[observed 2026-12-20]** Both sensors read about 41 C at probe after a
  warm reboot, against 26-33 C in the earlier cold, driverless probes.
- **[verified 2026-12-20]** `tools/imx296_capture_debug.sh` (root) turns on
  the RTCPU/VI trace, runs a short capture and saves the trace and `dmesg`.
  The trace shows the NVCSI setup the firmware chose: PORT B, 1 lane, D-PHY,
  1188 Mbps, settle times autoconfigured.

### libimx296 on hardware
- **[verified 2026-12-20] VI timestamps are system-counter time, not
  CLOCK_MONOTONIC**, although V4L2 flags them `ts-monotonic`. They ran
  16.93 s ahead of the dequeue time. The ARM system counter (`cntvct_el0`,
  31.25 MHz) read 16.946 s ahead of CLOCK_MONOTONIC at the same moment: it
  counts from SoC power-on, CLOCK_MONOTONIC from kernel start (bootloader
  and boot menu in between). Converted with that offset, a frame is dequeued
  a median **16.4 ms** after its timestamp: one readout (1088 lines x
  14.8 us = 16.1 ms) plus about 0.3 ms. So the timestamp is the **start of
  frame**, matching NVIDIA's code [R19]; on this global-shutter sensor that is
  about the end of exposure. `libimx296` measures the offset for every frame
  (NTP can slew CLOCK_MONOTONIC) and also hands out the raw counter time.
- **[verified 2026-12-20] VI's own buffers (V4L2 MMAP) are mapped uncached.**
  One CPU pass over a frame takes 3.5 ms there, on the first and second pass
  alike, against 0.4 ms in cached host memory (USERPTR). VI accepts USERPTR
  buffers, so `libimx296` uses them by default.
- **[verified 2026-12-20] When the consumer is slow, VI skips frames without
  a sequence gap.** With a 40 ms callback for 3 s at 60 fps: 74 frames
  delivered, 0 sequence gaps, and 98 frames missing by timestamp.
  `StreamStats::missed` counts timestamp gaps over 1.5 frame periods. The
  first version of the hardware test hit this: a content check in the
  callback on MMAP buffers (~32 ms per frame) gave 52 fps with no reported
  drop.
- **[verified 2026-12-20] Paths for frames to reach CUDA**, all on CAM0:
  USERPTR into `cudaHostAlloc` mapped memory works, and a kernel reads the
  frame in place (the library's `--cuda` path). `cudaHostRegister` on VI's
  MMAP buffers also works (use `cudaHostGetDevicePointer`; the device
  reports `canUseHostPointerForRegisteredMem = 0`). Direct GPU access to
  pageable memory does not (`pageableMemoryAccess = 0`).
- **[verified 2026-12-20]** `imx296_stream`, both cameras, 5 s each run:
  60.001 fps, period sd 0.36 us, no dropped or missed frames, in every case
  below.
  - Default: dequeue latency p50 16.3 ms, p99 16.4 ms.
  - `--cuda`: the RAW10 statistics kernel reading the frame in place takes
    0.25 ms (p99 0.29 ms).
  - Under `--load cpu=6,mem=2`: latency p99 19.4-21.9 ms, max 25.8 ms.
- **[verified 2026-12-20]** NVIDIA's control names are labels ("Preferred
  Stride", "Frame Rate"); `v4l2-ctl` shows them lower-cased with `_`.
  `libimx296` uses the `v4l2-ctl` form.
- **[verified 2026-12-20]** At the default `-O2` (RelWithDebInfo), GCC 13 did
  not vectorise the pixel loops: about 3 ms per frame against 0.4 ms at
  `-O3`. `pixel.cc` is built with `-O3`.

### Two cameras (`imx296_pair`)
- **[observed 2026-12-20] The two free-running cameras drift apart by
  2.27 ppm** (`imx296_pair --seconds 120 --restarts 20`, 60 fps setting,
  7200 frames each, no drops). Against the Jetson system counter the frame
  periods were 16666.160 us (CAM0, -30.4 ppm vs nominal 16666.667 us) and
  16666.197 us (CAM1, -28.2 ppm); these include the Jetson counter's own
  error, which cancels in the difference. The paired offset (CAM1 - CAM0)
  grew 2.268 us/s, the same to three decimals as the two period fits, with
  0.46 us scatter about the line. So the phase slips a whole frame every
  ~122 minutes, and two frames are at worst half a frame (8.3 ms) apart
  within an hour. Equal settings do not lock the cameras: each has its own
  crystal. One run only; temperature dependence is **[open]**.
- **[observed 2026-12-20]** Each camera's timestamps scatter 1.3-1.5 us
  about its own linear fit, but the pair only 0.46 us: most of the
  per-camera wander is common to both (likely the Jetson counter or
  temperature), so it cancels when the cameras are compared.
- **[observed 2026-12-20] Back-to-back starts give a repeatable offset.**
  Over 20 sessions in which CAM0 and then CAM1 started streaming, the
  offset at start was -5.09 ms median (min -5.35, max -3.82, sd 0.47 ms):
  set by the start sequence, not random. A coordinated software start
  therefore lands within about +-0.5 ms of a predictable offset, which the
  2.27 ppm drift then moves by 0.14 ms per minute.
- **[verified 2026-12-20] A VMAX change mid-stream lengthens exactly one
  frame, cleanly and deterministically.** `imx296_steer --probe` sets the
  `frame_rate` control to the value for VMAX 1125 + L from a frame callback
  and restores 1125 in the next callback. Over 15 pulses each of L = 1 and
  L = 10 on CAM1: the period of the **3rd frame after the writing callback**
  grew by +15 us and +148 us (theory 14.815 and 148.148 us; timestamps have
  1 us resolution) every time, the next period was nominal again, the image
  brightness was unchanged (exposure is kept by the driver), and there were
  no VI errors, drops or missed frames.
- **[verified 2026-12-20] The two cameras can be phase-locked without
  trigger wiring.** `imx296_steer --lock --seconds 300`: from a start offset
  of -5.33 ms, one 360-line correction on CAM1 locked them within 0.30 s.
  For the next 300 s the offset (CAM1 - CAM0) stayed within -6..+10 us
  (mean +2.1 us, sd 4.3 us), with 48 single-line corrections on CAM0 (one
  every 6.2 s; implied drift 2.37 ppm), 18000 frames per camera, no drops,
  missed frames or VI errors. Each correction stretches one frame by
  14.8 us (0.09%).
  - Frames can only be lengthened: the driver's `frame_rate` control tops
    out at 60 fps (VMAX 1125). So the controller delays whichever camera is
    ahead.
  - The resolution is one line (14.8 us), so the locked offset is a
    sawtooth of about one line.
  - A first controller deciding on single samples with a half-line deadband
    made 702 corrections in a 10-minute simulation instead of ~90: a whole
    line correction from just over +7.4 us lands just inside -7.4 us, and
    1 us timestamp noise tips it back. It now decides on the mean of 15
    pairs with a 0.6-line deadband (`PhaseLockController`, simulated in
    `imx296_pair_test`).
  - The XTR trigger input remains the hardware route to sub-line sync.

### Review of the R23/R25 findings on our hardware
[R23]'s changelog reports fixes made on colour sensors with JetPack 6. Ours
follows mainline [R1] on each point, so each was checked here:
- **[verified 2026-12-20] Exposure control works and is linear.** R23 had a
  bug that left exposure stuck. CAM0, gain 0, fixed scene: signal above the
  black level 1.3, 3.4, 7.0, 14.2, 28.5, 57.5, 116.1, 234.2 at 100, 250,
  500, 1000, 2000, 4000, 8000, 16000 us, doubling with each doubling of
  exposure.
- **[verified 2026-12-20] No "black line" here.** R23 saw one bad row on
  every capture and changed `0x30af` to `0x0b` (the RPi production value,
  a Sony fix for a missing MIPI frame-end packet with fast trigger) and
  wrote `MIPIC_AREA3W` (0x4182). With mainline's `0x30af = 0x09`, 40
  frames per camera show no row more than 2 counts from its neighbours,
  and those follow scene edges. `MIPIC_AREA3W` already reads 0x0440
  (1088) at power-on and while streaming, so it needs no write.
  **[open]** Whether `0x0b` matters once trigger mode is used.
- **[upstream 2026-12-20] The auto black-level servo may oscillate.** R23
  measured BLKLEVELAUTO (on in mainline and in our driver) swinging
  +-1.5 counts at 7-9 Hz at low gain and +-35 counts at 38-44 Hz at 30 dB,
  with capped-lens dark frames and a mid-stream on/off A/B, and turned it
  off (cost: no compensation of slow thermal drift). **[verified
  2026-12-20]** Repeated here (see "Dark frames" below): no fast
  oscillation, but the servo wanders slowly by 1-10 counts peak-to-peak
  above 24 dB, while with it off the black level is steady and predictable.
  The driver now turns it off and compensates BLKLEVEL per gain.
- **[upstream 2026-12-20] GAINDLY.** Our driver used mainline's 0x08 (gain
  applies immediately); the RPi production driver and R23 use 0x09 (gain
  latched one frame later, with exposure). **[verified 2026-12-20]** 0x08
  never split a frame here, but it puts gain one frame ahead of exposure.
  The driver now uses 0x09 plus group hold; see "Exposure, gain and control
  timing" below.
- **[verified 2026-12-20]** R23's "fuse ID" control is SENSOR_INFO
  (0x3148), which reads 0xca00 on both our sensors; it does not tell
  units apart. Our 0x314e-0x3154 values do (see "I2C" below).
- **[upstream 2026-12-20]** [R23] and [R25] work around V4L2 skipping a
  control write when the value is unchanged by setting value-1 and then
  the value. `nv_imx296` does not need this: `set_mode` writes the stored
  values at every stream start.
- **[upstream 2026-12-20]** [R25] gets zero-copy by allocating an
  `NvBufSurface` first and setting `preferred_stride` to its pitch, then
  queueing the surfaces as `V4L2_MEMORY_DMABUF`. That is the route for
  `memory:NVMM` / GStreamer interop; for CUDA alone our USERPTR into
  `cudaHostAlloc` memory is simpler. R25 also sets `preferred_stride` again
  after `S_FMT`, in case the driver only applies it then; ours is checked
  after `S_FMT` (`bytesperline` must be 64-aligned), so a failure would show.
- **[upstream 2026-12-20]** R23 documents an external (XTR) fast-trigger
  mode for the Raspberry Pi board: active-low 1.8 V input, pulse width =
  exposure (+14.26 us), driven through an inverting level stage. The
  Inno-Maker module brings its trigger out differently (see "Vendor
  hardware"), so only the sensor side carries over.

### Exposure, gain and control timing (`imx296_expgain`)
Both cameras, 2026-12-20, still indoor scene under steady light, 57 fps
(so that any mains flicker would average out instead of freezing in phase),
48 frames per point, means over a 4x4-subsampled mask of pixels that do not
saturate. Report and CSV: `imx296_expgain --report --csv`; values in the
model's `[exposure]`, `[gain]`, `[black_level]` and `[control_latency]`.
- **[verified 2026-12-20] Exposure is linear down to one line.** Signal
  against the programmed number of lines (1 to 768) at 0, 12 and 24 dB fits
  a straight line with residual sd 0.05-0.24 counts. The worst point is
  within 1-3% of its signal, at a few lines. The minimum request (29 us = 1
  line + 14.26 us) gives a real, proportional exposure.
- **[observed 2026-12-20] Light flicker:** at 1 ms exposure the frame mean
  varies by 0.01-0.25% (sd), at 57 or 60 fps alike: this room's light has no
  flicker that matters. Not a test of mains-lit scenes.
- **[observed 2026-12-20] Black level and exposure offset are not yet
  separable.** Extrapolated to zero lines, the signal at each gain is
  slightly above black; fitting that excess against the slope over three
  gains gives black 59.8 / 59.9 counts and an extra exposure of 6 / 10 us
  (CAM0 / CAM1), not the 14.26 us mainline uses [R1]. The two cameras
  disagree, and a black level that moves with gain would look the same.
  **[observed 2026-12-20]** The dark frames (below) settle the black
  level: with the servo on it is 59.90 / 59.88 at 0 dB and 59.84 / 59.86
  at 12 dB (steady there). The 0 dB fits are too imprecise for the offset
  (+-16 us); the 12 dB fits give 6.9 / 11.0 us.
- **[observed 2026-12-20] Rerun with the servo-off driver: the offset is
  about 9.5 us (CAM0) and 12 us (CAM1), still not pinned.** Same scene and
  settings, after a fresh boot, lens uncapped (report
  [`expgain_servo_off_2026-12-20.toml`](data/imx296/reports/expgain_servo_off_2026-12-20.toml)).
  The tool's own three-gain fit gives black 59.67 counts and t0 11.7 / 13.3
  us. Using instead the black the dark frames predict for the driver's
  per-gain BLKLEVEL (59.78 / 59.86 / 60.19 at 0 / 12 / 24 dB on CAM0,
  59.79 / 59.89 / 60.28 on CAM1) gives t0 per gain:

  | Camera | 0 dB | 12 dB | 24 dB |
  |---|---|---|---|
  | CAM0 | 6.3 us | 7.8 us | 9.5 us |
  | CAM1 | 9.7 us | 11.4 us | 12.1 us |

  The result is very sensitive to black: an error of 0.1 counts moves t0
  by about 7 us at 0 dB, 1.7 us at 12 dB and 0.44 us at 24 dB. The 24 dB
  values are the best estimate (+-1-2 us, given the BLKLEVEL rounding and
  the temperature difference from the dark run). The rise with gain
  suggests the predicted black is slightly low. Both cameras are below
  mainline's 14.26 us, and they differ by about 2.5 us. **[open]** Measure
  black in the same session at 24-30 dB on a dim scene (capture lit, cap
  the lens, capture dark) to pin it to below 1 us.
- **[verified 2026-12-20] Rerun with the servo-off driver, other results
  unchanged.** Exposure linear (residual sd 0.02-0.23 counts); 3 dB gain
  steps within +-0.06 dB of the setting up to 30 dB on both cameras (and to
  48 dB on CAM0, though marked clipped from 33 dB); 0.1 dB steps within
  0.02 dB; 0 dropped frames and 0 VI errors over 14,048 frames.
- **[verified 2026-12-20] Gain matches the setting in 0.1 dB steps.** The
  slope between two exposures (black cancels) compared at the same line
  pair: 3 dB steps chained from 0 stay within +-0.1 dB of the setting up to
  30 dB on both cameras; 0.1 dB steps measure 0.10, 0.20, 0.30, 0.50, 1.0 dB
  near 0 and near 24 dB (within 0.03 dB, a few CAM1 points up to 0.06 dB
  low).
- **[observed 2026-12-20] From ~33 dB the means clip.** With 1 line the
  minimum exposure, CAM1's brighter scene saturates 18-26% of pixels at
  48 dB, and on both cameras noise of 40-57 counts around the 60-count black
  level drives 1-8% of pixels to 0. Points with more than 0.2% of the mask
  clipped are marked invalid in the report (from 33 dB on CAM0, 36 dB on
  CAM1); their chained values still look right on CAM0 (within 0.23 dB at
  48 dB) but not on CAM1. **[open]** 33-48 dB with a dim, uniform target.
- **[verified 2026-12-20] Which frame a change lands on.** Written from
  frame n's callback (16.35-16.8 ms after frame n's timestamp, the end of
  its readout), at 57 fps:
  - exposure (VMAX/SHS1 under REGHOLD): frame n+2 when the write starts by
    about 16.37 ms, n+3 from about 16.43 ms, mixed in between. Our callbacks
    run right at that edge, so it is n+2 or n+3 about half and half. Code
    that needs a fixed latency should write later in the frame (always n+3)
    or tag frames by their measured level.
  - gain alone: n+1 with GAINDLY 0x08 (gain applies immediately), n+2 with
    0x09, one frame later when written after about 16.56 ms; never a split
    frame (top and bottom halves always agree).
  - No change was ever split across a frame: the IMX296 reads out a
    global-shutter frame with the settings latched for it.
- **[verified 2026-12-20] Gain and exposure written together could land on
  different frames.** Gain +6 dB with exposure halved should leave the
  level unchanged. With the old driver, gain (a separate I2C write about
  1 ms after the exposure write, outside REGHOLD) and exposure were a frame
  apart in about half of the trials, giving one frame at +93% or -50%,
  with GAINDLY 0x08 and 0x09 alike. **Fix (driver and library):** the
  driver implements tegracam's group hold (`group_hold` control; REGHOLD
  held across all writes) and uses GAINDLY 0x09; `SetControls` wraps
  several fields in the hold. Result: 0 of 24 trials off by more than 0.1%
  on either camera. `ctest -L hw` now checks it. **[verified 2026-12-20]**
  Re-checked with the servo-off driver after a fresh boot, lens uncapped:
  `ctest -L hw` passes on both cameras, worst frame 0.7% (CAM0) and 0.5%
  (CAM1) off for +6 dB with exposure halved. (With the lens capped the scene
  is too dark for this check.) tegracam adds the
  `GROUP_HOLD` control by itself: listing it in the driver's control list
  fails the probe with -22 ("enabled in framework by default").
- **[verified 2026-12-20]** `MIPIC_AREA3W`, `0x30af` and the black-line
  question: see the R23/R25 review above.

### Dark frames (`imx296_dark`)
Both cameras, 2026-12-20, lens capped, sensors at 48-49 C after an hour of
streaming, 60 fps, minimum exposure (1 line) unless stated, 64 full-frame
images per point. Statistics are over all 1456 x 1088 pixels. Report:
[`data/imx296/reports/dark_2026-12-20.toml`](data/imx296/reports/dark_2026-12-20.toml);
values in the model's `[black_level]`, `[noise]` and `[dark_current]`.
BLKLEVEL and BLKLEVELAUTO were written over `/dev/i2c-N` while streaming,
then restored; the driver also rewrites them at every stream start.
- **[verified 2026-12-20] The cap is light-tight.** At 24 dB, 16 ms reads
  0.17-0.21 counts above 1 line, all of it dark current.
- **[verified 2026-12-20] BLKLEVEL (0x3254) sets black one-to-one.** At 0
  dB, 0x3c, 0x80 and 0x100 read 59.90, 127.90 and 255.90 (always 0.10
  low). The tool uses 0x100 to measure high-gain noise without clipping at 0.
- **[verified 2026-12-20] With the auto black-level servo off, black falls
  with gain, predictably.** BLKLEVELAUTO 0xf0: black = 59.79 - 0.307 x (G
  - 1), with G the linear gain (10^(dB/20)): 59.9 at 0 dB, 58.9 at 12,
  55.2 at 24, 50.4 at 30, 40.9 at 36, -16.5 (below the set level) at 48 dB.
  The two cameras agree within 0.3 counts. The fit residual is below 0.05
  counts up to 33 dB and below 1 count to 48 dB. It is an offset of -0.3
  counts before the amplifier, amplified with the gain. In 10 s the frame
  mean moves only 0.04 counts sd at 24 dB and 0.28 at 48 dB. Everything
  here was measured at 48-49 C; how it varies with temperature is not
  measured, and is a non-goal (see the warm-up item below).
- **[verified 2026-12-20] With the servo on (mainline's setting and the
  driver's until 2026-12-20, BLKLEVELAUTO 0x01), black stays near 60 but
  wanders.** Up to 6 dB the
  servo makes no difference. From 24 dB the frame mean wanders slowly: sd
  0.17-0.43 counts at 24 dB, 0.36-1.1 at 36 dB, 1.2-1.8 at 48 dB; 5-10
  counts peak-to-peak in 10 s at 48 dB. Its strongest component is at the
  0.1-0.2 Hz resolution limit of a 10 s series, so it is slower than that.
  It also under-corrects at high gain: 64-frame means at 42-48 dB ranged
  from 13 to 62 counts. This is not the fast +-35 count oscillation R23
  reports at 30 dB, but it is the same servo misbehaving.
- **[verified 2026-12-20] Driver change: servo off, BLKLEVEL follows the
  gain.** `nv_imx296` now writes BLKLEVELAUTO 0xf0 at stream start, and
  with every gain it writes BLKLEVEL = 60 + round(0.307 x (G - 1))
  (`imx296_blklevel_for_gain` in `kernel/imx296_timing.h`, unit-tested):
  60 at 0 dB, 65 at 24, 79 at 36, 137 at 48 dB. It is written under
  REGHOLD with the gain. Checked with controls only (`imx296_dark
  --driver-check`, report
  [`dark_driver_2026-12-20.toml`](data/imx296/reports/dark_driver_2026-12-20.toml)):
  the median black is 59.4-60.7 counts at every gain from 0 to 45 dB on
  both cameras, and 61.9 / 63.5 (CAM0 / CAM1) at 48 dB, where the linear
  formula slightly under-compensates.
  - **Known effect: one frame per gain change.** BLKLEVEL takes effect one
    frame before the gain, because GAINDLY 0x09 delays the gain to match the
    exposure and BLKLEVEL has no such delay. That frame's black is off by
    the change in compensation, 0.307 x (G_new - G_old) counts: under 1
    count for 0.1 dB steps, about 0.3 per dB at 24 dB, 1.2 at 30 dB, 4.7
    at 42 dB and 8.4 from 47 to 48 dB. A 0 -> 48 dB jump gives one frame at
    137 counts instead of 60; 48 -> 0 dB gives one at about 10.
    Writing BLKLEVEL a frame later from the driver would sit on the same
    latch edge that frame callbacks write at (about 16.5 ms after frame
    start), so it was not tried. **[open]** Flag that frame in the library.
  - **[observed 2026-12-20] Cold start is brief, so it is not measured.**
    Everything above was measured at 48-49 C after an hour of streaming.
    After a fresh boot, the sensors were already at 44.8 C (CAM0) and 45.1 C
    (CAM1) when the first stream started, about one minute after boot. They
    reached 46.9 C within the next few minutes. Any temperature dependence
    of the -0.307 x (G - 1) offset, and so of the compensation, matters only
    in that short warm-up. A robot is unlikely to be operating that soon
    after power-on, and a short settling wait would cover it if needed. The
    cold-start check is dropped; see Non goals.
- **[verified 2026-12-20] Read noise.** Temporal sd per pixel: 0.43-0.45
  counts at 0 dB (near the 0.29 quantization floor), 0.9 at 12 dB, 2.6-2.7
  at 24 dB, 10.3-10.8 at 36 dB, 41-43 at 48 dB. From 24 dB it is a constant
  0.163 (CAM0) and 0.171 (CAM1) counts times the gain. Converting it to
  electrons needs the conversion gain from a photon transfer curve
  **[open]**.
- **[verified 2026-12-20] About half the temporal noise is row noise.**
  Row means about the frame mean move with sd 0.47-0.57 of the remaining
  per-pixel noise at high gain (0.17 at 0 dB): horizontal banding that
  changes every frame, which averaging along a row does not reduce.
  **[open]** Whether the sensor can output its optical-black pixels as a
  per-frame row reference.
- **[verified 2026-12-20] Fixed pattern is small.** DSNU (spatial sd of
  the 64-frame average, its temporal noise removed) is 0.07-0.09 counts at
  0 dB and 0.045-0.05 counts times the gain at high gain. The row and column
  fixed patterns are 0.008 and 0.004 times the gain.
- **[observed 2026-12-20] Dark current is negligible at video exposures.**
  0.73-0.91 counts/s at 0 dB (frame mean), so 0.016 counts at 16 ms.
  Measured with the servo off, at 1 line to 195 ms (5 fps beyond 16 ms).
- **[observed 2026-12-20] Hot pixels.** Thresholds are referred to 0 dB
  (excess over the median divided by the gain) and must exceed 6 sd of the
  average's noise.
  - At 1 line: 20 / 13 pixels over 2 counts, 7 / 8 over 5, 0 / 1 over 20
    (CAM0 / CAM1). These are offset defects, not dark current: they do not
    grow with exposure and scale with gain. Worst: CAM0 (1264, 567) +17.5
    counts; CAM1 (1394, 1014) +68, which saturates from about 24 dB.
  - At 195 ms: about 1000 over 2 counts, 140 over 5, 17 over 20 per camera.
    Worst dark-current pixels: CAM0 (309, 506) about 530 counts/s; CAM1
    (910, 126) about 2000 counts/s at 0 dB.
  - A defect map for correction is a later step.
- **[observed 2026-12-20]** Going from 5 fps back to 60 fps, the library
  reports about 11 "missed" frames per change. These are timestamp gaps
  during the frame-rate change, not lost frames (0 sequence gaps, 0 VI
  errors).

### I2C, from userspace without a driver
- **[verified 2026-12-20]** The sensor answers at `0x1a` with no driver and no
  overlay, as user `jetson` in groups `i2c` and `gpio`. CTRL00 (0x3000) reads
  0x01 (standby). SENSOR_INFO (0x3148) reads 0xca00 = IMX296LL (mono), as
  mainline expects [R1]. The sensor must leave standby before SENSOR_INFO can be read.
- ~~**[observed 2026-12-20]** The camera GPIO lines are unclaimed inputs ...
  the enable lines may not gate power or XCLR.~~ Invalid: those tests drove the
  wrong pins (see "Device-tree GPIO numbers" above).
- **[verified 2026-12-20]** On a stock boot the boot firmware already
  configures the real lines as outputs: PCC.03 (mux select), PH.06 and PAC.00
  (enables), with no driver claiming them. The mux select rests low, which
  selects CAM0, matching a forum report that the dev kit drives it low by
  default [R12]. `/sys/kernel/debug/gpio` does not show their levels, because
  no consumer has claimed them.
- **[verified 2026-12-20] The enable lines PH.06 and PAC.00 do not power or
  reset the sensors.** A marker written to BLKLEVEL (0x3254) on each sensor
  survived both lines being held low for 2 s, and both sensors kept answering
  throughout. The cameras are powered permanently.
- **[verified 2026-12-20] The enable pads are configured to drive, so the
  module itself ignores the enable.** Read with `busybox devmem` at the pad
  registers taken from mainline `pinctrl-tegra234.c` [R15] (bank base
  0x2430000, AON 0xc300000; the same table gives PAC.06 = 0x2448030, the
  address forum users confirmed [R17]):

  | Pad | Register | Value | Meaning |
  |---|---|---|---|
  | PH.06 (CAM0_PWDN) | 0x02434008 | 0x0001 | GPIO (bit 10 = 0), not tristated (bit 4 = 0), no pull |
  | PAC.00 (CAM1_PWDN) | 0x02448058 | 0x1003 | same, plus Schmitt input (bit 12) |
  | PCC.03 (mux select, works) | 0x0c302038 | 0x0001 | same as PH.06 |

  So the "GPIO defaults to input-only" problem reported on JetPack 6 [R17]
  does not apply to these pads. The carrier spec routes CAM0_PWDN and
  CAM1_PWDN to pin 6 of J20 and J21 as 1.8 V outputs, with no level shifter,
  and the 3.3 V camera supply (pin 1) is not switched [R16]. Pin 6 of the
  22-pin connector should reach the module's CAM_IO0 "Power Enable" (J1 pin
  11 [R5]), since the Raspberry Pi numbering runs the other way. The module
  stays powered with it held low, so it appears to ignore the line or hold it
  up on board. **[open]** A multimeter on J20 pin 6 while the line toggles
  would confirm this. Note that NVIDIA staff say the camera path does not
  support sensor trigger mode [R18]. **For the driver:** a reset line cannot return a sensor
  to defaults, and registers persist across driver unload and reload. So every
  stream-on must write every register the driver depends on, trigger and
  strobe off included, and idle means standby rather than power-off.
- ~~**[observed 2026-12-20] Problem:** the I2C mux does not seem to isolate the
  ports ... either only one sensor is reachable, or both sensors share the
  bus.~~ Resolved below: only one sensor was ever reachable, because the probe
  drove the wrong pin.
- **[verified 2026-12-20] The mux works, and both modules are fine.** With
  the CAM0 ribbon unplugged, nothing answers while PCC.03 is low, and the CAM1
  module answers while it is high: sensor IMX296LL at `0x1a` (32.6 C), `0x37`,
  and a blank EEPROM at 0x50-0x53. Every earlier "both ports" reading came from
  the CAM0 module, because the probe was toggling PCC.07, an unrelated pin, and
  the mux stayed on its default (CAM0). `tools/imx296_i2c_probe.sh` now finds
  PCC.03 by name.
- **[verified 2026-12-20] With both cameras connected, the ports are
  isolated.** Each port reports its own IMX296LL, `0x37` and blank EEPROM. The
  temperatures differ (27.1 C and 25.9 C), and a value written to BLKLEVEL
  (0x3254) on one sensor does not appear on the other: 0x5a written to CAM0
  and 0xa5 to CAM1 read back as 0x5a and 0xa5, then both were restored to
  0x3c.
- **[observed 2026-12-20]** All four EEPROM pages (0x50-0x53, FT24C08A) read
  0xff: blank, so the modules carry no calibration data.
- **[observed 2026-12-20] Power-on register state** is saved in
  `data/imx296/registers/`. The two sensors differ only in TMDOUT (last
  temperature) and in undocumented registers **0x314e-0x3154**:
  `90 c8 9c c8 4a 01 18` (CAM0) and `04 c9 9c 88 cc c4 07` (CAM1). That looks
  like a per-chip ID, which would let software tell the modules apart without
  writing the EEPROM. **[verified 2026-12-20]** Re-read after two reboots
  (with the driver loaded and streaming), both values were unchanged, so it
  is a stable per-unit ID.
- **[observed 2026-12-20]** Power-on defaults are set up for a 74.25 MHz INCK:
  INCKSEL 0x3089-0x308c = `80 0f 80 0c` and CTRL418C = 0xe8 (232), mainline's
  74.25 MHz values [R1]. They say nothing about the crystal fitted, so the
  driver must write the 54 MHz values. Other defaults: VMAX 1130, HMAX 0x122,
  BLKLEVEL 0x3c, GTTABLENUM 0xc5. SENSOR_INFO already read 0xca00 here,
  because the earlier probe had taken the sensor out of standby.
- **[observed 2026-12-20]** All 256 registers of the device at `0x37` read 0
  on both modules.
- **[observed 2026-12-20]** An unknown device answers at `0x37` and reads
  zeros. **[open]** Find out what it is: an Inno-Maker trigger/strobe
  controller, or something on the carrier.
- **[observed 2026-12-20]** Temperature (TMDOUT 0x301e, latched with 0x301d)
  read 31-33 C, then 38.1 C after repeated standby exits. Plausible for room
  and board temperature, which supports the mainline formula
  T = 246.312 - 0.304 x TMDOUT [R1].

### Sensor constants (to be measured)
- **[upstream]** From mainline [R1]: line time is HMAX periods of an internal 74.25 MHz clock,
  whatever the INCK crystal. HMAX 1100 gives 14.815 us per line. VMAX >= height
  + 30, so the fastest full frame is 60.38 fps, and exactly 60 fps is VMAX 1125.
  Exposure is (VMAX - SHS1) lines + 14.26 us. Gain is 0..480 in 0.1 dB steps.
- **[upstream 2026-12-20]** INCK is **54 MHz** on the Inno-Maker modules,
  not the 37.125 MHz often assumed for IMX296 boards. Two vendor sources
  agree. Inno-Maker's own Raspberry Pi overlay
  (`FAQ/Old_Manual/.../vc_mipi_imx296.dtbo` in [R4]) sets the `inck`
  fixed-clock to `0x337f980` = 54,000,000 Hz. Their current README uses the
  stock Raspberry Pi `dtoverlay=imx296`, which also sets 54 MHz [R2]. The
  vendor manual [R5] never states it. Mainline INCKSEL for 54 MHz:
  `{0xb0, 0x0f, 0xb0, 0x0c}`, CTRL418C 168 [R1]. **[verified 2026-12-20]**
  With those values the measured frame period is 16.6661 ms against
  16.6667 ms expected (VMAX 1125 x HMAX 1100 / 74.25 MHz); a different
  crystal would be off by tens of percent.
- **[upstream 2026-12-20]** The same vendor overlay uses 1 data lane at a link
  frequency of 1,188,000,000 Hz (`0x46cf7100`) [R4], matching mainline's
  nominal 1188 Mb/s [R1].
- **[open]** The vendor tools don't mention the device at `0x37`. Their old
  overlay lists an "inno,imx296-i2c" (ATSHA204) at `0x64`, which does not
  answer here.
- **[upstream 2026-12-20]** `0x37` is on the camera module, not the carrier.
  The vendor manual's `i2cdetect` of a Pi 5 camera bus, where each port has its
  own bus, shows it next to the sensor and EEPROM [R5]. It is undocumented. Full
  vendor review: [`docs/innomaker_review.md`](docs/innomaker_review.md).

### Vendor hardware (from the Inno-Maker manual [R5], see the review)
- **[upstream 2026-12-20]** **External trigger (J3) must idle high.** TRIG+
  drives an optocoupler LED (200 Ω on board). Its output follows TRIG+ without
  inversion and has a 10 kΩ pull-down. Exposure = low pulse width + 14.26 us,
  and the frame rate follows the pulse rate. Left unconnected, the trigger
  input is held low. Idle-high draws about 10 mA at 3.3 V. **[open]** Can a
  Jetson 40-pin GPIO drive that?
- **[verified 2026-12-20]** The vendor `imx296_trigger` binary [R4] (disassembled)
  writes 0x300A=1, 0x3000=1, 0x3000=0, 0x300B=TRIGEN, 0x30AE=LOWLAGTRG,
  0x300A=0. In mainline names: XMSTA stop, standby toggle, TRIGEN, fast
  trigger, XMSTA start. It uses `I2C_SLAVE_FORCE`, writing past any bound
  driver. The comments in `i2c.py` [R4] mislabel 0x300A as "register hold";
  mainline names it CTRL0A.XMSTA [R1].
- **[upstream 2026-12-20]** On the Pi, trigger and strobe registers written
  from userspace only stick because `dtoverlay=imx296,always-on` [R2][R5] keeps the
  sensor powered. A tegracam driver power-cycles the sensor and rewrites it at
  stream-on, so **trigger and strobe have to be driver controls**.
- **[upstream 2026-12-20]** Strobe (J2) is an open-collector optocoupler
  output, 50 mA maximum. Its registers match mainline [R1]: CTRLTOUT 0x3026=0x0F,
  CTRLTRIG 0x3029=0x21, PULSE1/2 0x306D/0x3079, and UP/DN in lines (vendor
  default 0 to 300 lines). With a 3.3 V pull-up into a Jetson GPIO it gives
  kernel-timestamped frame timing for each camera, a planned characterization
  tool. **[open]** The PULSE reference point is undocumented.
- **[upstream 2026-12-20]** J1 pin 11 is CAM_IO0 "Power Enable" and pin 12 is
  CAM_IO1 "LED". The connector carries 2 data lanes, but the sensor uses 1.
- **[upstream 2026-12-20]** Lens: M12, 2.8 mm, F2.2, about 148° diagonal, TV
  distortion < −17%. **There is no IR-cut filter on the mono version.**
  Calibrate with a wide-angle or fisheye model.

## Non goals

### Replacing NVIDIA's `tegra-camera.ko`

This project ships a sensor driver (`nv_imx296.ko`) that plugs into NVIDIA's
camera stack. It does not patch, rebuild or replace NVIDIA's prebuilt
`tegra-camera.ko`, even where that would remove a limitation.

**Why:**
- **It is the whole capture path, and nothing else can drive it.**
  `tegra-camera.ko` contains the VI capture driver (which talks to the camera
  RTCPU firmware), the NVCSI setup, the `/dev/videoN` devices and media
  graph, the frame buffers, hardware start-of-frame timestamps, capture
  timeout and error recovery, and the tegracam sensor framework. Mainline
  Linux has no replacement for Orin: `drivers/staging/media/tegra-video`
  supports only Tegra20 and Tegra210, and is not built in this kernel. See
  the learnings under "NVIDIA camera framework".
- **The sensor driver has to fit NVIDIA's framework anyway.** NVIDIA's VI
  code reads the sensor's mode properties through `to_camera_common_data()`
  [R19], so even a stock-module setup needs a tegracam sensor driver.
- **The gains would be cosmetic.** The main limitation found so far is that
  NVIDIA's framework has no mono pixel format. Users who patched one in had
  to rebuild `tegra-camera.ko` and still hit "Unsupported pixel format"
  errors [R22]. NVIDIA's supported route for mono sensors is to declare them
  as Bayer [R20], [R21]. The RAW10 data on the CSI link is the same either
  way, so the only gain would be a label: frames say "RG10" instead of
  "Y10", and our software treats them as mono.
- **The cost and risk are high.** NVIDIA publishes no R39 source for this
  module (the nearest is the `rel-38` mirror [R19]), many other NVIDIA
  modules depend on it, and a mismatch in its shared structures compiles
  cleanly and then corrupts kernel memory. A replaced module would also have
  to be rebuilt and re-validated after every JetPack update, and users of
  this repo would be running modified NVIDIA code rather than the stock
  module.

The limitations we accept instead, and how we handle them, are in the
learnings: the Bayer label for mono data, tegracam not passing control
changes to the driver while the sensor is off, and the `conftest.h`
stand-in that must be re-checked after JetPack updates.

### Optimizing black level for temperature or cold start

The driver's black-level compensation (BLKLEVEL = 60 + round(0.307 x (G - 1)),
see the learnings under "Dark frames") is fitted at the sensor's warm
operating temperature, 48-49 C. This project does not measure it at other
temperatures, add temperature-dependent compensation, or tune it for the
first minutes after power-on.

**Why:**
- **The cold period is short.** After a fresh boot the sensors read 45 C
  about one minute later, when the first stream started.
- **The target application will not see it.** A robot is unlikely to be
  operating within the first minute after power-on. If it is, waiting a
  short settling time before relying on absolute black is enough.
- **It matters little in practice.** The error is an offset of a fraction
  of a count at low gain. At high gain it can be removed with a dark
  reference or by subtracting black per frame, without any driver change.

## Provenance

`src/core/*`, `src/cuda/*`, `tools/load_generator.*`, `tools/gs_load.cc`
(was `rs_load.cc`), `tests/clock_sync_test.cc`, `tests/allan_test.cc`,
`tests/cuda_selftest.cc` and `tests/check_cuda_free.sh` are copied from the
author's realsense repo [R14] at commit `5c032ee` (MIT). The namespace is renamed from
`realsense` to `gscam` and the `rs_` prefixes to `gs_`. Each file says so in
its header.

Register values and timing constants come from mainline Linux
`drivers/media/i2c/imx296.c` [R1] (Laurent Pinchart, GPL-2.0). Vendor documents
are linked, not copied: see [Resources](#resources).

## Resources

Sources this repo relies on, cited in the text as `[Rn]`. Each entry says what
was taken from it. Primary sources (code, specifications, vendor files) come
first. Forum and third-party reports are secondary: they are only used where a
primary source or our own measurement agrees.

### Sensor and drivers
- **[R1]** Linux kernel, `drivers/media/i2c/imx296.c` (Laurent Pinchart,
  GPL-2.0).
  https://github.com/torvalds/linux/blob/master/drivers/media/i2c/imx296.c
  Register map, init table, PLL settings per INCK, timing and exposure math,
  gain range, temperature formula, sensor identification. The reference for
  our driver.
- **[R2]** Raspberry Pi Linux, `arch/arm/boot/dts/overlays/imx296-overlay.dts`
  (branch `rpi-6.6.y`).
  https://github.com/raspberrypi/linux/blob/rpi-6.6.y/arch/arm/boot/dts/overlays/imx296-overlay.dts
  The overlay Inno-Maker's instructions use; it sets INCK to 54 MHz.
- **[R3]** Linux kernel, `include/dt-bindings/gpio/tegra234-gpio.h`.
  https://github.com/torvalds/linux/blob/master/include/dt-bindings/gpio/tegra234-gpio.h
  Tegra234 device-tree GPIO numbering (port×8+pin). Also installed here as
  [R10].

### Camera module (Inno-Maker)
- **[R4]** Inno-Maker, `cam-imx296raw-trigger` repository.
  https://github.com/INNO-MAKER/cam-imx296raw-trigger
  Raspberry Pi setup, `i2c.py` (trigger, strobe, EEPROM), the `imx296_trigger`
  binary, and legacy drivers and overlays (54 MHz INCK, 1 lane, 1188 MHz link).
  Reviewed in [`docs/innomaker_review.md`](docs/innomaker_review.md).
- **[R5]** Inno-Maker, *IMX296 Sensor Module User Manual*, V2.0.2, 2026-02-04
  (`CAM-IMX296RAW-UserManual-V202.pdf` in [R4]).
  https://github.com/INNO-MAKER/cam-imx296raw-trigger/blob/HEAD/CAM-IMX296RAW-UserManual-V202.pdf
  Connector pinout, trigger and strobe circuits and registers, EEPROM, lens.
  Vendor copyright; linked, not redistributed.

### Jetson platform (NVIDIA)
- **[R6]** NVIDIA, Jetson Linux R39.2.2 (JetPack), as installed on the test
  host: kernel `6.8.12-1029-tegra`, packages `nvidia-l4t-*` 39.2.2.
  The platform everything here is verified on.
- **[R7]** NVIDIA, *Jetson Orin Nano Developer Kit Carrier Board
  Specification*, SP-11324-001. From the Jetson Download Center:
  https://developer.nvidia.com/embedded/downloads
  Camera connectors J20/J21 and the camera I2C mux.
- **[R8]** NVIDIA, `tegra234-p3767-camera-p3768-imx219-dual.dtbo`, in `/boot`
  from package `nvidia-l4t-kernel-dtbs` [R6].
  Reference for the camera overlay: CSI ports, I2C mux, GPIO lines, header name
  and compatible strings.
- **[R9]** NVIDIA, out-of-tree kernel headers (`nvidia-l4t-kernel-oot-headers`
  [R6]), `/usr/src/nvidia/nvidia-public`: `media/tegracam_core.h`,
  `camera_common.h`, `Module.symvers`. The framework our driver builds on.
- **[R10]** Kernel headers (`linux-headers-6.8.12-1029-tegra` [R6]),
  `include/dt-bindings/gpio/tegra234-gpio.h`. The local copy of [R3].
- **[R15]** Linux kernel, `drivers/pinctrl/tegra/pinctrl-tegra234.c` (pad
  register offsets and bit layout):
  <https://github.com/torvalds/linux/blob/master/drivers/pinctrl/tegra/pinctrl-tegra234.c>
- **[R16]** NVIDIA, *Jetson Orin Nano Developer Kit Carrier Board
  Specification*, SP-11324-001 v1.3, December 2024, section 3.2 "Camera
  Connector" (tables 3-1, 3-2). Same document as [R7], newer revision.
- **[R19]** NVIDIA out-of-tree kernel sources (`linux-nv-oot`), branch
  `rel-38`, via the OE4T mirror: `drivers/media/i2c/nv_imx219.c` (the
  template for our driver), `drivers/media/platform/tegra/camera/`
  (`camera_common.c`, `sensor_common.c`, `tegracam_*.c`). No R39 branch is
  mirrored; its headers match the installed R39 ones except for the GPIO
  descriptors noted in the learnings.
  <https://github.com/OE4T/linux-nv-oot/tree/rel-38>

### Secondary: forums and third-party documentation
- **[R11]** Seeed Studio, *reComputer J401 carrier board: interfaces usage*.
  https://wiki.seeedstudio.com/J401_carrierboard_Hardware_Interfaces_Usage/
  `cam_i2cmux` example with select `TEGRA234_AON_GPIO(CC, 3)`.
- **[R12]** NVIDIA Developer Forums, *Jetson Orin Nano: use GPIO6 as GPIO pin
  and not CAM_MUX_SELECT*.
  https://forums.developer.nvidia.com/t/jetson-orin-nano-use-gpio6-as-gpio-pin-and-not-cam-mux-select/275743
  The dev kit drives the camera mux select low by default.
- **[R13]** NVIDIA Developer Forums, *Moving CSI-2 camera from CAM0 to CAM1 in
  Jetson Orin Nano device tree*.
  https://forums.developer.nvidia.com/t/moving-csi-2-camera-from-cam0-to-cam1-in-jetson-orin-nano-device-tree/329275
  CAM1 needs the `i2c@1` mux channel (`reg = <1>`).
- **[R17]** NVIDIA/jetson-gpio issue #120, "GPIO not working on Jetson Orin
  Nano Super Developer Kit", and the forum thread "Controlling GPIO output pin
  via gpioset does not work in JP 6.x":
  <https://github.com/NVIDIA/jetson-gpio/issues/120>,
  <https://forums.developer.nvidia.com/t/controlling-gpio-output-pin-via-gpioset-does-not-work-in-jp-6-x/320308>
- **[R18]** NVIDIA Developer Forums, "Can't use CAM0_PWDN on Jetson Orin Nano
  DevKit over script":
  <https://forums.developer.nvidia.com/t/cant-use-cam0-pwdn-on-jetson-orin-nano-devkit-over-script/285388>

- **[R20]** NVIDIA Developer Forums, "What are mode_type/pixel_phase of
  monochrome sensors?" (Orin NX, mono IMX296, JetPack 5.1.2):
  <https://forums.developer.nvidia.com/t/what-are-mode-type-pixel-phase-of-monochrome-sensors/299729>
- **[R21]** NVIDIA Developer Forums, "How to adapt Monochrome Cameras?" (AGX
  Orin):
  <https://forums.developer.nvidia.com/t/how-to-adapt-monochrome-cameras/257981>
- **[R22]** NVIDIA Developer Forums, "Monochrome camera with pixel format Y10"
  (Orin NX, JetPack 5.1.2, unresolved Y10 patch):
  <https://forums.developer.nvidia.com/t/monochrome-camera-with-pixel-format-y10/326274>
- **[R23]** peclatj, `jetson-orin-nano-devkit-imx296-rpi-global-shutter`
  (tegracam IMX296 driver and overlays, colour IMX296LQ, JetPack 6; Orin
  NX and Orin Nano). Includes, merged 2026-09-06, the fixes of
  W. R. Seal-Foss's fork (`sealfoss/jetson-orin-nano-devkit-imx296-rpi-global-shutter`):
  annotated register table, BLKLEVELAUTO off, GAINDLY 1-frame, `0x30af`
  and `MIPIC_AREA3W` changes, 1280x720 at 90 fps mode, experimental
  external trigger and its how-to. Its README says the mono IMX296LL and
  two-camera streaming were not hardware-tested there. Consulted for
  register values and findings; no code taken:
  <https://github.com/peclatj/jetson-orin-nano-devkit-imx296-rpi-global-shutter>
- **[R24]** clydemcqueen, `imx296` (backport of the mainline driver plus
  Orin Nano overlays, Raspberry Pi GS camera, JetPack 6.1; its README says
  it is in development and does not yet load). Consulted for overlay values
  only; no code taken:
  <https://github.com/clydemcqueen/imx296>
- **[R25]** sealfoss, `GStreamer-NV-IMX296-Camera-Source`
  (`nvimx296camerasrc`, MIT): GStreamer source for R23's driver with a
  fused CUDA ISP (debayer, RPi tuning colour) and NV12 `memory:NVMM` output;
  zero-copy via `V4L2_MEMORY_DMABUF` into `NvBufSurface`s whose pitch is
  imposed with `preferred_stride`. Colour only (no mono path). Consulted;
  no code taken:
  <https://github.com/sealfoss/GStreamer-NV-IMX296-Camera-Source>

### This project's lineage
- **[R14]** `realsense`: the author's earlier driver and characterization work
  for Intel RealSense T265/D455 on the same Jetson.
  https://github.com/sbow/realsense
  Source of the copied `gs_core`/`gs_cuda` code, tools and repo conventions.

## License

MIT for everything except the kernel module sources under `kernel/`, which are
GPL-2.0 because they derive from GPL kernel code. `kernel/imx296_timing.h` is
dual-licensed GPL-2.0 OR MIT so that userspace can use it.
