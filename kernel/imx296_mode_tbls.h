/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * imx296_mode_tbls.h - IMX296 register tables for nv_imx296.c
 *
 * The init table is copied from mainline drivers/media/i2c/imx296.c
 * (Copyright 2019 Laurent Pinchart, GPL-2.0), where it is described as
 * "extracted from vendor data that is entirely undocumented. The first
 * register write is required to activate the CSI-2 output."
 */
#ifndef IMX296_MODE_TBLS_H
#define IMX296_MODE_TBLS_H

#include <media/camera_common.h>

#include "imx296_timing.h"

struct imx296_reg {
	u16 addr;
	u8 val;
};

static const struct imx296_reg imx296_init_table[] = {
	{ 0x3005, 0xf0 },
	{ 0x309e, 0x04 },
	{ 0x30a0, 0x04 },
	{ 0x30a1, 0x3c },
	{ 0x30a4, 0x5f },
	{ 0x30a8, 0x91 },
	{ 0x30ac, 0x28 },
	{ 0x30af, 0x09 },
	{ 0x30df, 0x00 },
	{ 0x3165, 0x00 },
	{ 0x3169, 0x10 },
	{ 0x316a, 0x02 },
	{ 0x31c8, 0xf3 },	/* exposure-related */
	{ 0x31d0, 0xf4 },	/* exposure-related */
	{ 0x321a, 0x00 },
	{ 0x3226, 0x02 },
	{ 0x3256, 0x01 },
	{ 0x3541, 0x72 },
	{ 0x3516, 0x77 },
	{ 0x350b, 0x7f },
	{ 0x3758, 0xa3 },
	{ 0x3759, 0x00 },
	{ 0x375a, 0x85 },
	{ 0x375b, 0x00 },
	{ 0x3832, 0xf5 },
	{ 0x3833, 0x00 },
	{ 0x38a2, 0xf6 },
	{ 0x38a3, 0x00 },
	{ 0x3a00, 0x80 },
	{ 0x3d48, 0xa3 },
	{ 0x3d49, 0x00 },
	{ 0x3d4a, 0x85 },
	{ 0x3d4b, 0x00 },
	{ 0x400e, 0x58 },
	{ 0x4014, 0x1c },
	{ 0x4041, 0x2a },
	{ 0x40a2, 0x06 },
	{ 0x40c1, 0xf6 },
	{ 0x40c7, 0x0f },
	{ 0x40c8, 0x00 },
	{ 0x4174, 0x00 },
};

/*
 * One mode for now: the full 1456x1088 array, RAW10, 1 lane. Must match the
 * mode0 node of the device-tree overlay (dt/). Cropped and binned modes are
 * characterization work for later.
 */
enum {
	IMX296_MODE_1456X1088_60FPS,
};

static const int imx296_60fps[] = {
	60,
};

static const struct camera_common_frmfmt imx296_frmfmt[] = {
	{ { IMX296_WIDTH, IMX296_HEIGHT }, imx296_60fps,
	  ARRAY_SIZE(imx296_60fps), 0, IMX296_MODE_1456X1088_60FPS },
};

#endif /* IMX296_MODE_TBLS_H */
