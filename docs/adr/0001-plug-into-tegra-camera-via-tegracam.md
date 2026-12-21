# 0001. Plug into NVIDIA's tegra-camera.ko via tegracam; do not replace it

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

JetPack ships no IMX296 driver. NVIDIA's prebuilt `tegra-camera.ko` is the
whole capture path on Orin: the VI capture driver (which hands requests to the
camera RTCPU firmware), the NVCSI setup, the `/dev/videoN` devices and media
graph, videobuf2 buffers, hardware start-of-frame timestamps, capture timeout
and error recovery, and the tegracam/camera_common sensor framework. Mainline
Linux has no replacement: `drivers/staging/media/tegra-video` supports only
Tegra20 and Tegra210, and `CONFIG_VIDEO_TEGRA` is not set in this kernel.
NVIDIA's VI channel code calls `to_camera_common_data()` on the sensor subdev
and reads its device-tree mode properties [R19], so a plain mainline-style
V4L2 sensor driver would not work.

## Decision

Ship a tegracam sensor driver, `nv_imx296.ko`, built out of tree against the
installed headers and `Module.symvers` [R9]: structure from NVIDIA's
`nv_imx219.c` [R19], register sequence from mainline `imx296.c` [R1]. Do not
patch, rebuild or replace `tegra-camera.ko`, even where that would remove a
limitation, because:

- nothing else can drive the capture hardware;
- the sensor driver has to fit NVIDIA's framework anyway;
- the main gain would be cosmetic: a mono pixel format ("Y10" instead of
  "RG10") for identical RAW10 data ([0002](0002-declare-mono-as-raw10-bayer-rggb.md));
  users who patched one in still hit "Unsupported pixel format" [R22];
- the cost and risk are high: no R39 source is published (nearest is
  `rel-38` [R19]), other NVIDIA modules depend on it, a mismatch in shared
  structures compiles cleanly and corrupts memory, and a replacement would
  have to be rebuilt and re-validated after every JetPack update.

## Consequences

- We accept the Bayer label ([0002](0002-declare-mono-as-raw10-bayer-rggb.md))
  and the `conftest.h` stand-in ([0003](0003-conftest-stand-in-checked-before-build.md)).
- We work around framework behaviour in the driver: tegracam does not pass
  control changes on while the sensor is off nor replay them at stream start
  ([0006](0006-stream-start-rewrites-every-register.md)); it starts controls
  at their range minimum, so the driver sets the DT defaults at probe; it adds
  the `GROUP_HOLD` control itself and fails the probe (-22) if the driver
  lists it too.
- R39 changed the power-rail structs to GPIO descriptors, so `rel-38` driver
  sources do not build unchanged.
- The module must be rebuilt for each kernel/JetPack
  ([0005](0005-dkms-autoinstall-off-boot-rebuild.md)).

## Evidence

- Commit `ba460a2` (driver, overlay, Non goals section).
- [Learnings: NVIDIA camera framework](../learnings.md#nvidia-camera-framework-tegracam-for-the-driver),
  [Bring-up on hardware](../learnings.md#bring-up-on-hardware-driver--overlay).
- [`kernel/nv_imx296.c`](../../kernel/nv_imx296.c).
- [R1], [R9], [R19], [R22]: [Resources](../../README.md#resources).
