# Changelog

All notable changes. The version matches `kernel/dkms.conf` and the CMake
project version. Dates are when the change was made; commit hashes are on
the `bringup-scaffolding` branch.

## Unreleased

### Build
- Tests, tools and examples build by default only when this repo is the
  top-level project (`JETSON_IMX296_BUILD_TESTS`, `JETSON_IMX296_BUILD_TOOLS`),
  so a project using it with `add_subdirectory()` gets only the libraries.
  Test paths use `PROJECT_SOURCE_DIR`. Fixes #2.

### Breaking: namespace and include paths
Programs using the library must update their includes and namespace.
- Namespace `gscam` is now `jetson_imx296`; `gscam::cuda` is now
  `jetson_imx296::gpu` (`cuda::` is NVIDIA's own namespace).
- Headers moved to `src/jetson_imx296/{core,imx296,gpu}/` and are included
  by full path: `#include "imx296/camera.h"` becomes
  `#include "jetson_imx296/imx296/camera.h"`, and `"imx296_timing.h"`
  becomes `"jetson_imx296/imx296_timing.h"`. The installed layout under
  `include/jetson_imx296/` is unchanged except `cuda/` is now `gpu/`.
- Include guards follow the path (`JETSON_IMX296_CORE_CLOCK_SYNC_H_`)
  instead of keeping realsense's.
- The `gs_`/`GS_` prefix is gone from CMake and tool names; everything uses
  the project prefix:
  - options `GS_WITH_CUDA`, `GS_BUILD_TESTS`, `GS_BUILD_TOOLS` are now
    `JETSON_IMX296_WITH_CUDA`, `JETSON_IMX296_BUILD_TESTS`,
    `JETSON_IMX296_BUILD_TOOLS`;
  - libraries `gs_core` and `gs_cuda` are now `jetson_imx296_core` and
    `jetson_imx296_gpu`, exported as `jetson_imx296::core` and
    `jetson_imx296::gpu` (`imx296` and `jetson_imx296::imx296` are unchanged);
  - the `gs_load` tool is now `imx296_load`, and the `gs_cuda_selftest`
    test is now `gpu_selftest`.
- Fixes #4: one source file can now use this library and the realsense repo.

## 1.0.0 (2026-12-21): bring-up complete

First complete version: both cameras capture on L4T R39.2.2, installable with
a fallback boot entry, rebuilt automatically after kernel updates, with a
library, tools, tests and characterization.

### Driver and install
- `nv_imx296` tegracam sensor driver: 1456x1088 RAW10 at up to 60.38 fps,
  1 lane, 54 MHz INCK; gain, exposure and frame-rate controls
  (ba460a2, 915677c).
- Group hold and GAINDLY 1-frame, so gain and exposure written together land
  on the same frame (3b38edc).
- Black-level servo off, BLKLEVEL follows the gain: black holds at about 60
  counts from 0 to 45 dB (f3af2ab).
- Dual-camera device-tree overlay; install script with a separate `imx296`
  boot entry, `--default` and an exact `--remove` (ba460a2, 14922cd).
- DKMS packaging with a boot-time rebuild service and a pre-build check of
  the `conftest.h` stand-in (4ddeaeb).

### Library and tools
- `libimx296`: discovery by port, V4L2 USERPTR capture, controls, start-of-
  frame timestamps on CLOCK_MONOTONIC, optional zero-copy CUDA (198fa5c).
- Two-camera pairing, drift measurement and phase steering without trigger
  wiring (f9245de, 72a3c76).
- Tools: `imx296_info`, `imx296_stream`, `imx296_pair`, `imx296_steer`,
  `imx296_expgain`, `imx296_dark`, `gs_load`, the I2C probe and the capture
  debug script.

### Characterization
- Frame timing, two-camera drift, exposure and gain response, control
  latency, black level, dark noise, dark current and hot pixels; values in
  `data/imx296/imx296_model.toml`, reports in `data/imx296/reports/`
  (3b38edc, f3af2ab, 6090ae2).

### Documentation and quality (2026-12-21)
- Device learnings moved to `docs/learnings.md`; ADRs in `docs/adr/`;
  diagrams in `docs/architecture.md`; troubleshooting in `docs/install.md`.
- Requirements, tests, library use, GStreamer and licence sections in the
  README; CMake install and package export; `examples/capture_one.cc`.
- Fixes: 64-bit overflow in `imx296_frame_ps` below about 4 fps; frame-rate
  input clamp; negative temperatures printed without a sign; register
  access length checks; SIGPIPE-safe DKMS cleanup in `install.sh`;
  `imx296_capture_debug.sh` no longer clears the kernel log or writes a
  fixed `/tmp` file; overlay I2C mux cell sizes.
- CI: shellcheck, checkpatch, CUDA-free build with warnings as errors, and
  the tests that need no hardware.
