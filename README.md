# IMX296 Mono (IMX296LLR) Jetson Orin Nano Super Driver and Characterization

A driver, tests and measured characterization for two Sony IMX296LLR global
shutter monochrome cameras (Inno-Maker CAM-IMX296Mono-GS) on an NVIDIA Jetson
Orin Nano Super developer kit. JetPack ships no IMX296 driver. Community
ports exist for the colour Raspberry Pi module on JetPack 6 ([R23], [R24]);
this repo covers the mono module, two cameras at once, on L4T R39.2.2.

**Status (2026-12-21): bring-up complete, characterization mostly done.**
The kernel driver (`kernel/nv_imx296.c`), the dual-camera overlay and the
install script (DKMS, with a fallback boot entry) work on hardware: each
camera streams 1456x1088 RAW10 at 60.00 fps, alone or both at once, with no
dropped frames. The userspace library `libimx296` (discovery, capture,
controls, timestamps, zero-copy CUDA) and its tools and tests work on both
cameras. Timing, two-camera sync, exposure, gain, black level and dark noise
are measured; photon transfer and LED latency remain (see
[Characterization](#characterization)). See [`docs/install.md`](docs/install.md)
for the current working method; it is kept up to date with every change.

## Contents
- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Characterization](#characterization)
- [Driver API](#driver-api)
- [Tools](#tools)
- [Tests](#tests)
- [Using libimx296 in another project](#using-libimx296-in-another-project)
- [GStreamer, Argus and OpenCV](#gstreamer-argus-and-opencv)
- [Layout](#layout)
- [Architecture](#architecture) (diagrams in `docs/architecture.md`, decisions in `docs/adr/`)
- [Design invariants](#design-invariants)
- [Device learnings](#device-learnings) (in `docs/learnings.md`)
- [Non goals](#non-goals)
- [Contributing](#contributing)
- [Provenance](#provenance)
- [Resources](#resources)
- [License](#license)

## Requirements

**Hardware:**
- NVIDIA Jetson Orin Nano Super developer kit (P3768 carrier, P3767-0005
  module). Other Orin carriers need their own overlay.
- One or two Inno-Maker CAM-IMX296Mono-GS modules (IMX296LLR) on the
  dev kit's 22-pin CSI connectors CAM0 (J20) and CAM1 (J21), each with a
  22-pin (Jetson) to 15-pin (module J1) camera cable. The trigger and strobe
  pins are not used.

**Software (tested only on these versions):**
- L4T R39.2.2, kernel `6.8.12-1029-tegra`, Ubuntu 24.04. On any
  other release the build's `conftest.h` stand-in must be re-checked first;
  the DKMS pre-build check does this and refuses to build on a mismatch
  ([ADR 0003](docs/adr/0003-conftest-stand-in-checked-before-build.md)).
- JetPack's `nvidia-l4t-kernel-headers` and `nvidia-l4t-kernel-oot-headers`.
- `dkms`, `make`, `gcc`, `device-tree-compiler` (for the driver and overlay).
- `cmake` >= 3.22, a C++20 compiler, `python3` >= 3.11 (TOML check in the
  tests); optional CUDA (JetPack's) for `jetson_imx296_gpu`.
- `v4l-utils` (`v4l2-ctl`) for the manual checks in `docs/install.md`;
  `i2c-tools` and `gpiod` for `tools/imx296_i2c_probe.sh`.

## Quick start

    ./init.sh                       # build userspace libraries and tools, run unit tests (-DJETSON_IMX296_WITH_CUDA=OFF to skip CUDA)
    tools/imx296_i2c_probe.sh       # no driver needed: sensor identity, temperature, EEPROM on each port

    sudo apt install dkms           # builds the module, and rebuilds it at boot after kernel/JetPack updates
    dt/build.sh                     # build the overlay
    sudo setup/install.sh --default # install them, add an "imx296" boot entry and make it the default ("primary" untouched, still in the menu)
    sudo reboot

    # after booting the imx296 entry:
    build/imx296_info               # cameras, ports, nodes, format, controls
    build/imx296_stream --seconds 10 --save frames   # rate, jitter, drops, latency; saves PGMs
    build/imx296_pair --seconds 120 # drift and offset between the two cameras
    build/imx296_steer --lock --seconds 60   # phase-lock the two cameras (within ~one line, 14.8 us)
    build/imx296_expgain --report expgain.toml   # exposure, gain, control latency (still, lit scene; ~10 min)
    build/imx296_dark --report dark.toml         # black level, noise, dark current, hot pixels (lens capped; ~12 min)
    ctest --test-dir build -L hw --output-on-failure # hardware smoke test, both cameras

**`setup/install.sh` runs as root and changes the boot configuration.** It
installs a kernel module, copies an overlay to `/boot`, adds a boot entry to
`/boot/extlinux/extlinux.conf` (after saving a backup of it) and, with
`--default`, makes that entry the default. The stock `primary` entry is not
changed and stays in the boot menu as the fallback. To undo everything:

    sudo setup/install.sh --remove  # removes the module, overlay, boot entry and service; "primary" is the default again
    sudo reboot

Read [`docs/install.md`](docs/install.md) before installing: it explains each
step, how to pick the boot entry, how to capture, how to roll back, and what
to do when something goes wrong ("Troubleshooting").

## Characterization

Measured results go in [`data/imx296/imx296_model.toml`](data/imx296/imx296_model.toml).
Every value is tagged verified, observed, upstream or open.

| Topic | State | Tool |
|---|---|---|
| Frame timing, drops, timestamp meaning | measured: 60.001 fps, 0.36 us jitter, no drops; timestamp = start of frame | `imx296_stream`, `ctest -L hw` |
| Two-camera offset and drift | measured: 2.27 ppm drift, slips a frame every ~122 min | `imx296_pair` |
| Two-camera phase lock (no trigger wiring) | works: held within -6..+10 us for 300 s | `imx296_steer --lock` |
| GPU path | measured: zero copy, 0.25 ms RAW10 kernel per frame | `imx296_stream --cuda` |
| Latency under host load | observed (one run each): p99 16.4 ms idle, 19-22 ms loaded; not repeated with `--rt` | `imx296_stream --load` |
| Exposure-to-host latency (LED stimulus) | planned | |
| Exposure and gain response, control latency | measured: exposure linear (residual 0.24 counts), gain within 0.1 dB to 30 dB, new settings land 2-3 frames after the write, gain and exposure on the same frame | `imx296_expgain`, `ctest -L hw` |
| Black level | measured (lens capped); driver now holds black at 59.4-60.7 counts from 0 to 45 dB (servo off, BLKLEVEL follows the gain); one frame off per gain change; cold-start dependence not measured (warm-up takes about a minute; non-goal) | `imx296_dark`, `--driver-check` |
| Exposure offset | estimated: about 9.5 / 12 us (CAM0 / CAM1, +-1-2 us) from the 24 dB fits, below mainline's 14.26 us; open: needs black measured in the same session | `imx296_expgain` |
| Dark noise, DSNU, dark current, hot pixels | measured: read noise 0.43 counts at 0 dB, 0.163-0.171 counts x gain from 24 dB (about half of it row-correlated); DSNU 0.05 x gain; dark current < 1 count/s; ~20 offset-defect pixels | `imx296_dark` |
| Photon transfer (conversion gain, full well, PRNU) | planned: needs a uniform lit target | |

Plots from the reports (`python3 tools/plots/plot_reports.py` regenerates
them):

| Black level vs gain | Dark noise vs gain | Gain accuracy |
|---|---|---|
| ![Black level vs gain, servo on, servo off and the driver's compensation](docs/images/black_level_vs_gain.png) | ![Temporal noise, row noise and DSNU vs gain](docs/images/dark_noise_vs_gain.png) | ![Measured minus set gain, 3 dB steps](docs/images/gain_error.png) |

## Driver API

`libimx296` (`src/jetson_imx296/imx296/`, CUDA-free) on top of the `nv_imx296` kernel
driver and NVIDIA's VI:

```cpp
#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pixel.h"
namespace im = jetson_imx296::imx296;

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
  `jetson_imx296::gpu::CudaPinnedAllocator` as `StreamConfig::allocator` and the GPU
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
- **Threading**: `on_frame` runs on the library's capture thread, so it must
  return within a frame period or frames are missed. Control changes may be
  made from inside it; `StopStreaming` may not. See the comments in
  `camera.h`.

A complete, buildable version of the snippet above is
[`examples/capture_one.cc`](examples/capture_one.cc).

`kernel/imx296_timing.h` holds the timing, exposure, gain, black-level
compensation and temperature arithmetic; `tests/imx296_timing_test.cc` checks it.

- **Two cameras** (`pair.h`): `FramePairer` matches the two cameras'
  frames by timestamp online (use `Frame::counter_ns`); `UnwrapOffsets`
  and `FitLine` turn the offsets into a drift measurement.
  `PhaseLockController` decides which camera to slow by how many lines to
  hold the offset at a target; the caller writes `frame_rate` for VMAX
  1125 + L in that camera's next frame callback and restores 60 fps in the
  callback after (see `tools/imx296_steer.cc`).

## Tools

Every tool prints its options with `--help`; each file's header comment
describes what it measures. In short:

`imx296_info` (cameras and controls), `imx296_stream` (rate, period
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
level per gain and on gain steps), `imx296_load` (synthetic CPU and memory
load, to test capture under load). Shell tools: `tools/imx296_i2c_probe.sh`
(sensor identity, temperature and EEPROM over I2C with no driver; stock boot
only) and `tools/imx296_capture_debug.sh` (a short capture with NVIDIA's
RTCPU/VI tracing on, for diagnosing capture errors; root).

## Tests

    ./init.sh                                         # configure, build, run every test that needs no camera
    ctest --test-dir build -LE hw --output-on-failure # the same tests, after a rebuild
    ctest --test-dir build -L hw --output-on-failure  # hardware test: needs both cameras and the driver

| Test | Checks | Needs |
|---|---|---|
| `imx296_timing_test` | Timing, exposure, gain, black-level and temperature arithmetic (`kernel/imx296_timing.h`) against hand-worked values | nothing |
| `imx296_pixel_test` | RAW10 word layout as VI writes it (MSB-aligned, replicated low bits, padded stride), unpacking and conversions on synthetic frames | nothing |
| `imx296_discovery_test` | Camera discovery on a fake sysfs tree copied from a real boot, with a RealSense on the low video numbers | nothing |
| `imx296_pair_test` | Frame pairing, offset unwrapping, line fits, the phase-lock controller | nothing |
| `clock_sync_test`, `allan_test` | Copied core: clock estimation, Allan deviation | nothing |
| `imx296_model_toml` | `data/imx296/imx296_model.toml` parses (Python `tomllib`) | python3 >= 3.11 |
| `invariant_cuda_free_libraries` | No CUDA in `jetson_imx296_core` or `libimx296` (sources and symbols) | `nm` |
| `gpu_selftest` | Pinned allocator and GPU statistics; skipped (77) without a GPU | CUDA build |
| `imx296_hw_test` (label `hw`) | Each camera and both together: format and stride, 60 and 30 fps with no drops, pixel layout, timestamp meaning, gain and exposure landing on the same frame; skips without cameras | both cameras, driver loaded, a lit scene for the last check |

## Using libimx296 in another project

The libraries are plain CMake targets. Either add this repo as a
subdirectory:

```cmake
add_subdirectory(path/to/jetson_imx296 jetson_imx296 EXCLUDE_FROM_ALL)
target_link_libraries(my_app PRIVATE imx296)   # and jetson_imx296_gpu for zero-copy GPU access
```

That builds only the libraries: tests, tools and examples are on by default only
when this repo is the top-level project (`JETSON_IMX296_BUILD_TESTS`, `JETSON_IMX296_BUILD_TOOLS`).

Or install it and use the exported package:

```sh
cmake -S . -B build && cmake --build build -j && sudo cmake --install build   # /usr/local by default
```

```cmake
find_package(jetson_imx296 REQUIRED)
target_link_libraries(my_app PRIVATE jetson_imx296::imx296)
```

[`examples/`](examples/) has a small program built both ways.

## GStreamer, Argus and OpenCV

- **Argus / `nvarguscamerasrc`: not supported.** The overlay declares the
  mono sensor as Bayer only because NVIDIA's framework has no mono format
  ([ADR 0002](docs/adr/0002-declare-mono-as-raw10-bayer-rggb.md)), and
  there is no ISP tuning for it; Argus would demosaic a mono image. Not
  tested.
- **GStreamer `v4l2src` delivers the raw frames** (verified 2026-12-21,
  GStreamer 1.24.2): caps `video/x-bayer, format=rggb10le, width=1456,
  height=1088, framerate=60/1`. For example, to record raw frames:

      gst-launch-1.0 v4l2src device=/dev/videoN num-buffers=60 \
          extra-controls="c,preferred_stride=2944" ! filesink location=frames.raw

  Always set `preferred_stride=2944`: with VI's default stride (2912 bytes)
  the last 16 pixels of every odd row are silently left as 0 (see
  `docs/install.md`, step 4). Each buffer is then 1088 rows of 2944 bytes
  (1472 words, the first 1456 image). The control keeps its value until
  changed, so a pipeline run after one of our tools may look right without
  it. The data is not what `rggb10le` means, though: each 16-bit word holds
  the 10-bit value in its top bits (`value << 6`), not its bottom bits, and
  the image is mono. GStreamer's Bayer elements would misread it, so treat it
  as raw transport and convert with `word >> 6` (or use the 16-bit word as
  is). The device node changes between boots; find it with
  `build/imx296_info`.
- **OpenCV:** wrap a frame without copying as
  `cv::Mat(f.height, f.width, CV_16UC1, f.data, f.stride_bytes)` inside
  `on_frame`. The 16-bit word is already a correctly scaled 16-bit image;
  `>> 6` gives 10-bit values. Copy it (`clone()`) to keep it past the
  callback.

## Layout

| Path | Contents |
|---|---|
| `kernel/nv_imx296.c`, `imx296_mode_tbls.h`, `Makefile` | tegracam sensor driver `nv_imx296.ko` (GPL-2.0) |
| `kernel/imx296_timing.h` | Integer timing math shared by the kernel driver and userspace |
| `kernel/dkms.conf`, `dkms-prebuild.sh` | DKMS package; the pre-build check skips kernels that no longer match `conftest.h` |
| `src/jetson_imx296/core/` | `jetson_imx296_core`: `BufferAllocator`, `ClockEstimator`, `ThreadSchedule`, Allan deviation (copied, see Provenance) |
| `src/jetson_imx296/imx296/` | `libimx296`: discovery, capture and controls (`camera.h`), pixel layout and conversions (`pixel.h`), two-camera pairing (`pair.h`) |
| `src/jetson_imx296/gpu/` | `jetson_imx296_gpu` (optional): CUDA pinned allocator, GPU frame statistics (8-bit and IMX296 RAW10) |
| `dt/` | Device-tree overlay source for both cameras, `build.sh` |
| `setup/install.sh` | Installs the module (DKMS) and overlay, adds or removes the `imx296` boot entry |
| `setup/nv_imx296-dkms-sync`, `nv_imx296-dkms.service` | Rebuilds and loads the module at boot after kernel or JetPack updates |
| `tools/imx296_i2c_probe.sh` | Userspace I2C probe of both ports (no driver) |
| `tools/imx296_capture_debug.sh` | Capture with NVIDIA's RTCPU/VI trace on, saved with `dmesg` (root) |
| `tools/imx296_info.cc`, `tools/imx296_stream.cc`, `tools/imx296_pair.cc`, `tools/imx296_steer.cc`, `tools/imx296_expgain.cc`, `tools/imx296_dark.cc` | Camera and control listing; streaming measurements; two-camera timing; phase steering and lock; exposure, gain and control latency; dark frames |
| `tools/sensor_i2c.h` | Sensor register reads and writes over `/dev/i2c-N` while streaming, for registers the driver has no control for |
| `tools/imx296_load.cc`, `tools/load_generator.*` | Synthetic CPU and memory load |
| `tools/plots/plot_reports.py` | Plots the reports in `data/imx296/reports/` into `docs/images/` (matplotlib) |
| `tests/` | Unit tests and the CUDA-free invariant check (`ctest -LE hw`); hardware smoke test (`ctest -L hw`) |
| `data/imx296/` | Measured device model; `registers/` power-on register dumps; `reports/` tool reports behind it (see `reports/README.md`) |
| `kernel/include/nvidia/conftest.h` | Stand-in for NVIDIA's generated header, needed to build a tegracam module (see learnings) |
| `examples/` | `capture_one.cc`: open a camera, stream, save a frame (builds in-tree and against the installed package) |
| `docs/` | `install.md` (current working method and troubleshooting), `learnings.md` (device learnings), `architecture.md` (diagrams), `adr/` (decision records), `innomaker_review.md` (review of the vendor material) |
| `.github/` | CI (shellcheck, checkpatch, CUDA-free build with warnings as errors, tests without hardware) and issue templates |

## Design invariants

Inherited from the realsense repo: core and device libraries are CUDA-free.
CUDA code lives only in `src/jetson_imx296/gpu/` (`jetson_imx296_gpu`), which depends on `jetson_imx296_core`
only. CMake walks the link graph of every library in `JETSON_IMX296_CUDA_FREE_LIBRARIES`
at configure time, and `tests/check_cuda_free.sh` checks sources and symbols.
`-DJETSON_IMX296_WITH_CUDA=OFF` must build every CUDA-free library and tool.
Verified 2026-12-21: with `-DJETSON_IMX296_WITH_CUDA=OFF` every tool builds with no
warnings, none of them links a CUDA or NVIDIA library (`ldd`), all 9 tests
pass (`gpu_selftest` is not built), the hardware test included, and
`imx296_stream --cuda` exits with "this build has no CUDA support" (status 2).

## Device learnings

The running list of what we learned about the sensor, the module, the board
and NVIDIA's camera framework, each entry dated and tagged [verified],
[observed], [upstream] or [open], is in
[`docs/learnings.md`](docs/learnings.md). Design decisions drawn from it are
recorded as ADRs in [`docs/adr/`](docs/adr/README.md).

## Non goals

Each is recorded, with the reasoning and the limitations we accept, as an ADR.

- **Replacing NVIDIA's `tegra-camera.ko`.** The project ships a sensor
  driver that plugs into NVIDIA's camera stack; it does not patch, rebuild
  or replace NVIDIA's prebuilt capture module, even where that would remove
  a limitation such as the missing mono pixel format.
  [ADR 0001](docs/adr/0001-plug-into-tegra-camera-via-tegracam.md).
- **Optimizing black level for temperature or cold start.** The black-level
  compensation is fitted at the warm operating temperature (48-49 C); the
  sensors reach about 45 C a minute after boot, before a robot would be
  working. [ADR 0015](docs/adr/0015-non-goal-black-level-temperature.md).

## Architecture

- [`docs/architecture.md`](docs/architecture.md): diagrams of the hardware
  topology, the frame path, camera discovery, the install, boot and DKMS
  lifecycle, control timing, and the two-camera phase lock.
- [`docs/adr/`](docs/adr/README.md): the design decisions, one record each,
  with context, consequences and evidence.

## Contributing

See [`CONTRIBUTING.md`](CONTRIBUTING.md): how learnings are tagged, the rule
that install changes update `docs/install.md` in the same commit, the
CUDA-free invariant, and the checks CI runs. Changes are listed in
[`CHANGELOG.md`](CHANGELOG.md).

## Provenance

`src/jetson_imx296/core/*`, `src/jetson_imx296/gpu/*`, `tools/load_generator.*`, `tools/imx296_load.cc`
(was `rs_load.cc`), `tests/clock_sync_test.cc`, `tests/allan_test.cc`,
`tests/cuda_selftest.cc` and `tests/check_cuda_free.sh` are copied from the
author's realsense repo [R14] at commit `5c032ee` (MIT). The namespace is renamed from
`realsense` to `jetson_imx296` (`realsense::cuda` to `jetson_imx296::gpu`), the
include guards and include paths to this repo's, and the `rs_` prefixes to
the project prefix (`jetson_imx296_`, `imx296_`). Each file says so in its header.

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
  Source of the copied `jetson_imx296_core`/`jetson_imx296_gpu` code, tools and repo conventions.

## License

MIT ([`LICENSE`](LICENSE)) for everything except:
- the kernel module sources and DKMS files under `kernel/`, and the
  device-tree overlay source `dt/*.dts`: GPL-2.0-only
  ([`LICENSE.GPL-2.0`](LICENSE.GPL-2.0)), because they derive from GPL
  kernel and NVIDIA code;
- `kernel/imx296_timing.h` and `kernel/include/nvidia/conftest.h`:
  dual-licensed GPL-2.0 OR MIT, so that userspace can use them.

Each file states its licence in an SPDX line. See
[ADR 0016](docs/adr/0016-licensing-split.md).
