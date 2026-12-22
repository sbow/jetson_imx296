# 0002. Declare mono data as RAW10 Bayer RGGB (RG10)

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The sensors are IMX296LL (mono; SENSOR_INFO 0xca00). NVIDIA's camera framework
has no mono pixel format, checked at every layer: the R39.2.2
`tegra-camera.ko` contains Bayer and YUV fourccs but no `Y10 `, `GREY`,
`Y12 `, `Y16 ` or `Y10B`, and its device-tree format strings are `bayer_*`,
`rgb_rgb88824`, `yuv_*`, `RAW10` and `RAW16` only; the `rel-38` source has no
Y/GREY entries in `extract_pixel_format`, `camera_common_color_fmts` or
`vi5_formats.h` [R19]. NVIDIA staff describe Bayer as the supported route for
mono sensors [R20][R21]. Users who patched in Y10 had to rebuild
`tegra-camera.ko` and still hit "Unsupported pixel format" [R22]. On the CSI-2
link a mono sensor sends the same RAW10 data type either way.

## Decision

The overlay declares each sensor as `mode_type = "bayer"`,
`pixel_phase = "rggb"`, `csi_pixel_bit_depth = "10"`. `libimx296` requests
`V4L2_PIX_FMT_SRGGB10` (RG10) and treats the frames as mono. No
demosaicing is done anywhere.

## Consequences

- Pixels are unchanged; only the label is wrong. Generic tools
  (`v4l2-ctl`, GStreamer) see a Bayer camera; anything that demosaics would
  produce a false-colour image.
- VI stores each pixel as a 16-bit word, `word = (v << 6) | (v >> 4)`;
  `v = word >> 6` ([0007](0007-hand-out-raw-frames.md)).
- The CCCC demosaic override NVIDIA staff also mention only matters for
  Argus/ISP, which this project does not use.
- Keeps [0001](0001-plug-into-tegra-camera-via-tegracam.md) intact: no change
  to NVIDIA's module.
- The community IMX296 port for this dev kit [R23] uses the same
  declaration (tested there only with the colour IMX296LQ).

## Evidence

- Commit `ba460a2` (overlay); verified on hardware in `915677c`.
- [Learnings: NVIDIA camera framework](../learnings.md#nvidia-camera-framework-tegracam-for-the-driver),
  [Bring-up on hardware](../learnings.md#bring-up-on-hardware-driver--overlay)
  (pixel layout).
- [`dt/tegra234-p3767-camera-p3768-imx296-dual.dts`](../../dt/tegra234-p3767-camera-p3768-imx296-dual.dts),
  [`src/jetson_imx296/imx296/pixel.h`](../../src/jetson_imx296/imx296/pixel.h).
- [R19]-[R23]: [Resources](../../README.md#resources).
