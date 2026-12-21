/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * IMX296 timing, exposure, gain and temperature arithmetic.
 *
 * Integer-only and dependency-free, so the same code runs in the kernel
 * driver (nv_imx296.c) and in userspace (libimx296, tests/imx296_timing_test).
 *
 * Constants come from mainline drivers/media/i2c/imx296.c (Laurent Pinchart,
 * GPL-2.0) and are tagged [upstream] until measured on our hardware; see
 * docs/learnings.md.
 *
 *  - Line time is HMAX periods of an internal 74.25 MHz clock, whatever the
 *    INCK crystal (INCK only changes the INCKSEL PLL settings).
 *  - Frame time is VMAX lines; VMAX >= height + 30 (mainline vblank minimum).
 *  - Exposure is (VMAX - SHS1) lines, plus a fixed 14.26 us
 *    (Inno-Maker / Sony documentation; measured lower here, about 9.5-12 us,
 *    see docs/learnings.md).
 *  - Analogue gain register: 0..480 in steps of 0.1 dB (0..48 dB).
 *  - Temperature: T[C] = 246.312 - 0.304 * TMDOUT.
 *  - Black-level compensation for gain: measured on our sensors (below).
 */
#ifndef IMX296_TIMING_H
#define IMX296_TIMING_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/math64.h>
typedef u32 imx296_u32;
typedef u64 imx296_u64;
typedef s32 imx296_s32;
#define IMX296_DIV_U64(n, d) div64_u64((n), (d))
#else
#include <stdint.h>
typedef uint32_t imx296_u32;
typedef uint64_t imx296_u64;
typedef int32_t imx296_s32;
#define IMX296_DIV_U64(n, d) ((n) / (d))
#endif

#define IMX296_WIDTH 1456u
#define IMX296_HEIGHT 1088u
#define IMX296_OP_CLK_HZ 74250000ull   /* HMAX unit */
#define IMX296_HMAX_DEFAULT 1100u      /* mainline; 14.815 us per line */
#define IMX296_VBLANK_MIN 30u          /* lines */
#define IMX296_VMAX_MAX 0xfffffu       /* 20-bit register field */
#define IMX296_EXPOSURE_OFFSET_PS 14260000ull /* 14.26 us added to SHS lines */
#define IMX296_GAIN_MAX 480u           /* 48.0 dB */
#define IMX296_UFPS_MAX 1000000000ull  /* 1000 fps: input clamp, far above any VMAX */

/* Line time in picoseconds (14814815 for HMAX 1100). */
static inline imx296_u64 imx296_line_ps(imx296_u32 hmax)
{
	return IMX296_DIV_U64((imx296_u64)hmax * 1000000000000ull +
			      IMX296_OP_CLK_HZ / 2, IMX296_OP_CLK_HZ);
}

/* Smallest VMAX (lines per frame) for an output height: height + vblank. */
static inline imx296_u32 imx296_vmax_min(imx296_u32 height)
{
	return height + IMX296_VBLANK_MIN;
}

/*
 * Frame period in picoseconds, rounded to the nearest. Divides in two steps
 * so that vmax * hmax * 1e12 cannot overflow 64 bits (it would below about
 * 4 fps); the result is the same as rounding vmax * hmax * 1e12 / clock.
 */
static inline imx296_u64 imx296_frame_ps(imx296_u32 vmax, imx296_u32 hmax)
{
	imx296_u64 q = (imx296_u64)vmax * hmax * 1000000ull; /* < 7e16 */
	imx296_u64 whole = IMX296_DIV_U64(q, IMX296_OP_CLK_HZ);
	imx296_u64 rem = q - whole * IMX296_OP_CLK_HZ;

	return whole * 1000000ull +
	       IMX296_DIV_U64(rem * 1000000ull + IMX296_OP_CLK_HZ / 2,
			      IMX296_OP_CLK_HZ);
}

/*
 * VMAX for a requested frame rate given in micro-fps (fps * 1e6, the
 * tegracam convention). Rounded to the nearest line, so the delivered rate is
 * as close as the line time allows; clamped to [vmax_min, VMAX_MAX].
 * ufps 0 gives VMAX_MAX (the slowest rate); ufps is clamped to
 * IMX296_UFPS_MAX so ufps * hmax cannot overflow.
 */
static inline imx296_u32 imx296_vmax_for_ufps(imx296_u64 ufps,
					     imx296_u32 hmax,
					     imx296_u32 height)
{
	imx296_u64 den, vmax;

	if (ufps == 0)
		return IMX296_VMAX_MAX;
	if (ufps > IMX296_UFPS_MAX)
		ufps = IMX296_UFPS_MAX;
	/* vmax = clk / (fps * hmax) = clk * 1e6 / (ufps * hmax) */
	den = ufps * hmax;
	vmax = IMX296_DIV_U64(IMX296_OP_CLK_HZ * 1000000ull + den / 2, den);
	if (vmax < imx296_vmax_min(height))
		vmax = imx296_vmax_min(height);
	if (vmax > IMX296_VMAX_MAX)
		vmax = IMX296_VMAX_MAX;
	return (imx296_u32)vmax;
}

/* Delivered frame rate in micro-fps for a VMAX, rounded to the nearest. */
static inline imx296_u64 imx296_ufps(imx296_u32 vmax, imx296_u32 hmax)
{
	imx296_u64 den = (imx296_u64)vmax * hmax;

	return IMX296_DIV_U64(IMX296_OP_CLK_HZ * 1000000ull + den / 2, den);
}

/*
 * Exposure lines for a requested exposure in microseconds: the fixed
 * IMX296_EXPOSURE_OFFSET_PS is subtracted first, then the rest is rounded to
 * the nearest line and clamped to [1, vmax] (the mainline driver's range;
 * SHS1 = vmax - lines). So 29 us gives 1 line, and an exposure longer than
 * the frame is cut to the frame. Whether the sensor honours SHS1 near 0 is
 * [open].
 */
static inline imx296_u32 imx296_exposure_lines(imx296_u64 exposure_us,
					      imx296_u32 vmax,
					      imx296_u32 hmax)
{
	imx296_u64 ps = exposure_us * 1000000ull, line = imx296_line_ps(hmax);
	imx296_u64 lines;

	ps = ps > IMX296_EXPOSURE_OFFSET_PS ? ps - IMX296_EXPOSURE_OFFSET_PS : 0;
	lines = IMX296_DIV_U64(ps + line / 2, line);
	if (lines < 1)
		lines = 1;
	if (lines > vmax)
		lines = vmax;
	return (imx296_u32)lines;
}

/* SHS1 register value (exposure start line) for a number of exposure lines. */
static inline imx296_u32 imx296_shs1(imx296_u32 lines, imx296_u32 vmax)
{
	return lines >= vmax ? 0 : vmax - lines;
}

/* Effective exposure in nanoseconds for a number of exposure lines. */
static inline imx296_u64 imx296_exposure_ns(imx296_u32 lines, imx296_u32 hmax)
{
	return IMX296_DIV_U64((imx296_u64)lines * imx296_line_ps(hmax) +
			      IMX296_EXPOSURE_OFFSET_PS + 500, 1000);
}

/* Gain register code for a gain in tenths of a dB, clamped to 0..480. */
static inline imx296_u32 imx296_gain_code(imx296_s32 gain_db10)
{
	if (gain_db10 < 0)
		return 0;
	if (gain_db10 > (imx296_s32)IMX296_GAIN_MAX)
		return IMX296_GAIN_MAX;
	return (imx296_u32)gain_db10;
}

/*
 * Black-level compensation (measured here, imx296_dark, 2026-12-20).
 * With the sensor's automatic black-level servo off (BLKLEVELAUTO 0xf0),
 * black falls with the linear gain G as BLKLEVEL - 0.307 * (G - 1) counts
 * (an offset before the amplifier; both sensors within 0.3 counts). The
 * driver adds that back to BLKLEVEL so black stays at the base level at
 * every gain. Fitted at 48-49 C; temperature dependence is not measured
 * (a non-goal, docs/adr/0015).
 */
#define IMX296_BLKLEVEL_BASE 60u            /* 0x3c, mainline */
#define IMX296_BLKLEVEL_COMP_PER_G_MILLI 307u /* counts per unit of (G - 1), x1000 */

/*
 * Linear gain x1000 at each whole dB, indexed by dB (0..48):
 * round(1000 * 10^(dB/20)). Not milli-dB.
 */
static const imx296_u32 imx296_gain_x1000_by_db[49] = {
	1000, 1122, 1259, 1413, 1585, 1778, 1995, 2239, 2512, 2818,
	3162, 3548, 3981, 4467, 5012, 5623, 6310, 7079, 7943, 8913,
	10000, 11220, 12589, 14125, 15849, 17783, 19953, 22387, 25119, 28184,
	31623, 35481, 39811, 44668, 50119, 56234, 63096, 70795, 79433, 89125,
	100000, 112202, 125893, 141254, 158489, 177828, 199526, 223872, 251189,
};

/* Linear gain x1000 for a gain in tenths of a dB (interpolated within a dB). */
static inline imx296_u32 imx296_gain_milli(imx296_s32 gain_db10)
{
	imx296_u32 code = imx296_gain_code(gain_db10), d = code / 10, f = code % 10;

	if (d >= 48)
		return imx296_gain_x1000_by_db[48];
	return (imx296_gain_x1000_by_db[d] * (10 - f) +
		imx296_gain_x1000_by_db[d + 1] * f + 5) / 10;
}

/* BLKLEVEL register value that holds black at IMX296_BLKLEVEL_BASE. */
static inline imx296_u32 imx296_blklevel_for_gain(imx296_s32 gain_db10)
{
	imx296_u32 g = imx296_gain_milli(gain_db10);

	return IMX296_BLKLEVEL_BASE +
	       (IMX296_BLKLEVEL_COMP_PER_G_MILLI * (g - 1000) + 500000) / 1000000;
}

/* Sensor temperature in milli-degrees Celsius from the 10-bit TMDOUT. */
static inline imx296_s32 imx296_temp_mc(imx296_u32 tmdout)
{
	return 246312 - 304 * (imx296_s32)(tmdout & 0x3ff);
}

#endif /* IMX296_TIMING_H */
