// SPDX-License-Identifier: GPL-2.0-only
/*
 * nv_imx296.c - Sony IMX296 tegracam sensor driver for Jetson
 *
 * Written for two Inno-Maker CAM-IMX296Mono-GS modules (IMX296LLR, mono
 * global shutter, 1-lane MIPI, 54 MHz INCK crystal on the module) on a
 * Jetson Orin Nano developer kit, L4T R39.2.2. See README.md and
 * docs/install.md in https://github.com/sbow/jetson_imx296.
 *
 * Derived from:
 *  - NVIDIA nv_imx219.c (tegracam driver structure),
 *    Copyright (c) 2015-2024 NVIDIA CORPORATION & AFFILIATES, GPL-2.0.
 *  - mainline drivers/media/i2c/imx296.c (register map, init sequence,
 *    INCK settings), Copyright 2019 Laurent Pinchart, GPL-2.0.
 *
 * Design notes (each is a verified finding, see docs/learnings.md; the
 * decisions are recorded in docs/adr/):
 *  - The module ignores the CAMx_PWDN line (DT "reset-gpios") and is always
 *    powered, so a "power off" does not reset the sensor and registers
 *    persist across driver reloads. set_mode() therefore writes every
 *    register this driver depends on, trigger and strobe off included.
 *  - Idle means standby (CTRL00.STANDBY), not power off.
 *  - NVIDIA's camera framework has no mono media-bus format, so the overlay
 *    declares RAW10 Bayer RGGB. The CSI-2 data type is RAW10 either way;
 *    userspace treats the frames as mono.
 *  - tegracam calls the control setters only while the sensor is powered
 *    and does not replay them at stream start, so set_mode() applies the
 *    current exposure, frame rate and gain values itself.
 *  - Gain is latched one frame later (GAINDLY 1-frame), so a gain and an
 *    exposure change written together land on the same frame.
 *  - tegracam's group_hold control holds REGHOLD across several control
 *    writes; without it each setter takes and releases REGHOLD itself.
 *  - The black-level servo is off; BLKLEVEL follows the gain.
 *
 * Serialization: tegracam calls the control setters with the V4L2 control
 * handler lock held, and set_mode/start/stop from the subdev stream path.
 * struct imx296 is only touched from those callbacks. set_mode reads the
 * current control values without the control lock (imx296_ctrl_value);
 * userspace does not change controls during STREAMON, and an s64 read is
 * single-copy atomic on arm64.
 *
 * Controls (tegracam units):
 *  - gain:       tenths of a dB, 0..480 (gain_factor 10), the register code.
 *                (also sets BLKLEVEL: the black-level servo is off and
 *                black is held at 60 by imx296_blklevel_for_gain)
 *  - exposure:   microseconds, rounded to whole lines of 14.815 us, plus the
 *                sensor's fixed 14.26 us; clamped to the frame time.
 *  - frame rate: micro-fps; sets VMAX, keeps the exposure in microseconds.
 *  - group_hold: added by tegracam; 1 holds REGHOLD, 0 releases it, so the
 *                writes in between are latched on the same frame.
 */

#include <nvidia/conftest.h>

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/regmap.h>

#include <media/tegra_v4l2_camera.h>
#include <media/tegracam_core.h>

#include "imx296_timing.h"
#include "imx296_mode_tbls.h"

/* Registers (mainline imx296.c names). Multi-byte values are little-endian. */
#define IMX296_CTRL00			0x3000
#define IMX296_CTRL00_STANDBY		BIT(0)
#define IMX296_CTRL08			0x3008
#define IMX296_CTRL08_REGHOLD		BIT(0)
#define IMX296_CTRL0A			0x300a
#define IMX296_CTRL0A_XMSTA		BIT(0)
#define IMX296_CTRL0B			0x300b	/* TRIGEN */
#define IMX296_CTRL0D			0x300d	/* window / binning */
#define IMX296_CTRL0E			0x300e	/* flips */
#define IMX296_VMAX			0x3010	/* 24-bit */
#define IMX296_HMAX			0x3014	/* 16-bit */
#define IMX296_TMDCTRL			0x301d
#define IMX296_TMDCTRL_LATCH		BIT(0)
#define IMX296_TMDOUT			0x301e	/* 16-bit, 10 bits used */
#define IMX296_BLKLEVELAUTO		0x3022
#define IMX296_BLKLEVELAUTO_ON		0x01
#define IMX296_BLKLEVELAUTO_OFF		0xf0
#define IMX296_CTRLTOUT			0x3026
#define IMX296_CTRLTRIG			0x3029
#define IMX296_PULSE1			0x306d
#define IMX296_PULSE2			0x3079
#define IMX296_INCKSEL(n)		(0x3089 + (n))
#define IMX296_SHS1			0x308d	/* 24-bit */
#define IMX296_LOWLAGTRG		0x30ae
#define IMX296_SENSOR_INFO		0x3148	/* 16-bit */
#define IMX296_SENSOR_INFO_MONO		BIT(15)
#define IMX296_GAIN			0x3204	/* 16-bit */
#define IMX296_GAINDLY			0x3212
#define IMX296_GAINDLY_NONE		0x08
#define IMX296_GAINDLY_1FRAME		0x09
#define IMX296_PGCTRL			0x3238
#define IMX296_PGCTRL_CLKEN		BIT(2)
#define IMX296_BLKLEVEL			0x3254	/* 16-bit */
#define IMX296_FID0_ROI			0x3300
#define IMX296_GTTABLENUM		0x4114
#define IMX296_CTRL418C			0x418c

/* INCK = 54 MHz on the Inno-Maker module (vendor overlays; [upstream]). */
static const u8 imx296_incksel_54mhz[4] = { 0xb0, 0x0f, 0xb0, 0x0c };
#define IMX296_CTRL418C_54MHZ		168

#define IMX296_DEFAULT_EXPOSURE_US	10000
#define IMX296_DEFAULT_UFPS		60000000

static const struct of_device_id imx296_of_match[] = {
	{ .compatible = "sony,imx296" },
	{ },
};
MODULE_DEVICE_TABLE(of, imx296_of_match);

static const u32 ctrl_cid_list[] = {
	TEGRA_CAMERA_CID_GAIN,
	TEGRA_CAMERA_CID_EXPOSURE,
	TEGRA_CAMERA_CID_FRAME_RATE,
	TEGRA_CAMERA_CID_SENSOR_MODE_ID,
	/* GROUP_HOLD: tegracam adds it itself and rejects a duplicate. */
};

/* Per-sensor state; see "Serialization" in the file header. */
struct imx296 {
	struct i2c_client		*i2c_client;
	struct v4l2_subdev		*subdev;
	struct camera_common_data	*s_data;
	struct tegracam_device		*tc_dev;
	u32				vmax;		/* lines per frame, as written */
	s64				exposure_us;	/* last requested, us (kept across frame-rate changes) */
	bool				group_hold;	/* REGHOLD held by userspace */
};

static const struct regmap_config sensor_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	/* No cache: TMDOUT, SENSOR_INFO and friends are volatile. */
	.cache_type = REGCACHE_NONE,
};

/* -------------------------------------------------------------------------
 * Register access
 */

/* Reads a 1-3 byte little-endian register value into *val. */
static int imx296_read(struct camera_common_data *s_data, u16 reg,
		       unsigned int len, u32 *val)
{
	u8 b[3] = { 0, 0, 0 };
	int err;

	if (WARN_ON(len < 1 || len > sizeof(b)))
		return -EINVAL;
	err = regmap_bulk_read(s_data->regmap, reg, b, len);
	if (err) {
		dev_err(s_data->dev, "read 0x%04x failed: %d\n", reg, err);
		return err;
	}
	*val = b[0] | (b[1] << 8) | (b[2] << 16);
	return 0;
}

/*
 * Writes len (1-3) bytes little-endian. *err accumulates the first failure:
 * once it is set, later writes are skipped, so a sequence can be checked
 * once at the end.
 */
static void imx296_write(struct camera_common_data *s_data, u16 reg,
			 unsigned int len, u32 val, int *err)
{
	u8 b[3] = { val & 0xff, (val >> 8) & 0xff, (val >> 16) & 0xff };
	int ret;

	if (*err)
		return;
	if (WARN_ON(len < 1 || len > sizeof(b))) {
		*err = -EINVAL;
		return;
	}
	ret = regmap_bulk_write(s_data->regmap, reg, b, len);
	if (ret) {
		dev_err(s_data->dev, "%u-byte write 0x%04x = 0x%x failed: %d\n",
			len, reg, val, ret);
		*err = ret;
	}
}

/* camera_common_sensor_ops byte accessors (debugfs, framework). */
static int imx296_read_reg(struct camera_common_data *s_data, u16 addr, u8 *val)
{
	u32 v = 0;
	int err = regmap_read(s_data->regmap, addr, &v);

	*val = v & 0xff;
	return err;
}

static int imx296_write_reg(struct camera_common_data *s_data, u16 addr, u8 val)
{
	int err = regmap_write(s_data->regmap, addr, val);

	if (err)
		dev_err(s_data->dev, "write 0x%04x = 0x%02x failed: %d\n",
			addr, val, err);
	return err;
}

/* -------------------------------------------------------------------------
 * Controls
 */

/*
 * Exposure and frame rate both end in SHS1, and VMAX changes must land with
 * the matching SHS1, so both are written inside a register hold.
 */
static int imx296_apply_timing(struct imx296 *priv, u32 vmax, s64 exposure_us)
{
	struct camera_common_data *s_data = priv->s_data;
	u32 lines, shs1;
	int err = 0;

	if (exposure_us < 0)
		exposure_us = 0;
	lines = imx296_exposure_lines((u64)exposure_us, vmax,
				      IMX296_HMAX_DEFAULT);
	shs1 = imx296_shs1(lines, vmax);

	/* Inside a userspace group hold, the release comes from it. */
	if (!priv->group_hold)
		imx296_write(s_data, IMX296_CTRL08, 1, IMX296_CTRL08_REGHOLD,
			     &err);
	imx296_write(s_data, IMX296_VMAX, 3, vmax, &err);
	imx296_write(s_data, IMX296_SHS1, 3, shs1, &err);
	/* Release the hold even if a write failed. */
	if (!priv->group_hold) {
		int err2 = 0;

		imx296_write(s_data, IMX296_CTRL08, 1, 0, &err2);
		if (!err)
			err = err2;
	}
	if (err)
		return err;

	priv->vmax = vmax;
	priv->exposure_us = exposure_us;
	dev_dbg(s_data->dev, "vmax %u (%llu ufps), exposure %lld us -> %u lines, shs1 %u\n",
		vmax, imx296_ufps(vmax, IMX296_HMAX_DEFAULT), exposure_us,
		lines, shs1);
	return 0;
}

/*
 * Group hold (TEGRA_CAMERA_CID_GROUP_HOLD): REGHOLD from 1 to 0 around
 * several control writes, so that exposure (VMAX, SHS1) and gain take
 * effect on the same frame. Without it gain, a separate I2C write about
 * 1 ms after the exposure write, can land one frame apart from it.
 */
static int imx296_set_group_hold(struct tegracam_device *tc_dev, bool val)
{
	struct imx296 *priv = tegracam_get_privdata(tc_dev);
	int err = 0;

	if (val == priv->group_hold)
		return 0;
	imx296_write(priv->s_data, IMX296_CTRL08, 1,
		     val ? IMX296_CTRL08_REGHOLD : 0, &err);
	/* A failed release still leaves the timing writes self-holding. */
	priv->group_hold = val && !err;
	return err;
}

/*
 * Gain, and with it BLKLEVEL: the black-level servo is off (see set_mode),
 * so BLKLEVEL is raised with gain to hold black at 60 counts
 * (imx296_blklevel_for_gain). Both are written under REGHOLD so that they
 * are latched together.
 */
static int imx296_set_gain(struct tegracam_device *tc_dev, s64 val)
{
	struct imx296 *priv = tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	int err = 0;

	if (!priv->group_hold)
		imx296_write(s_data, IMX296_CTRL08, 1, IMX296_CTRL08_REGHOLD,
			     &err);
	imx296_write(s_data, IMX296_GAIN, 2, imx296_gain_code((s32)val), &err);
	imx296_write(s_data, IMX296_BLKLEVEL, 2,
		     imx296_blklevel_for_gain((s32)val), &err);
	if (!priv->group_hold) {
		int err2 = 0;

		imx296_write(s_data, IMX296_CTRL08, 1, 0, &err2);
		if (!err)
			err = err2;
	}
	return err;
}

/*
 * Frame rate in micro-fps: sets VMAX to the nearest line (clamped to
 * [height + 30, 0xfffff]) and rewrites SHS1 so the exposure in microseconds
 * is kept, clamped to the new frame time. -EINVAL for val <= 0.
 */
static int imx296_set_frame_rate(struct tegracam_device *tc_dev, s64 val)
{
	struct imx296 *priv = tegracam_get_privdata(tc_dev);
	u32 vmax;

	if (val <= 0)
		return -EINVAL;
	vmax = imx296_vmax_for_ufps((u64)val, IMX296_HMAX_DEFAULT,
				    IMX296_HEIGHT);
	return imx296_apply_timing(priv, vmax, priv->exposure_us);
}

/* Exposure in microseconds at the current VMAX (see imx296_exposure_lines). */
static int imx296_set_exposure(struct tegracam_device *tc_dev, s64 val)
{
	struct imx296 *priv = tegracam_get_privdata(tc_dev);

	return imx296_apply_timing(priv, priv->vmax, val);
}

static struct tegracam_ctrl_ops imx296_ctrl_ops = {
	.numctrls = ARRAY_SIZE(ctrl_cid_list),
	.ctrl_cid_list = ctrl_cid_list,
	.set_gain = imx296_set_gain,
	.set_exposure = imx296_set_exposure,
	.set_frame_rate = imx296_set_frame_rate,
	.set_group_hold = imx296_set_group_hold,
};

/*
 * Current value of a tegracam s64 control, or def when the control is
 * missing or holds a value outside its range. For gain and exposure,
 * tegracam sets the range maximum to the DT maximum + 1 and uses that value
 * to mean "indeterminate", so it also maps to def.
 */
static s64 imx296_ctrl_value(struct camera_common_data *s_data, u32 id,
			     s64 def)
{
	struct v4l2_ctrl *ctrl;
	s64 v;

	if (!s_data->tegracam_ctrl_hdl)
		return def;
	ctrl = v4l2_ctrl_find(&s_data->tegracam_ctrl_hdl->ctrl_handler, id);
	if (!ctrl || !ctrl->p_cur.p_s64)
		return def;
	v = *ctrl->p_cur.p_s64;
	if (v < ctrl->minimum || v > ctrl->maximum)
		return def;
	if ((id == TEGRA_CAMERA_CID_GAIN || id == TEGRA_CAMERA_CID_EXPOSURE) &&
	    v == ctrl->maximum)
		return def;	/* max + 1 "indeterminate" sentinel */
	return v;
}

/* -------------------------------------------------------------------------
 * Power. The modules are always powered (verified); the enable/reset line
 * is driven anyway for modules that do honour it.
 */

static int imx296_power_on(struct camera_common_data *s_data)
{
	struct camera_common_power_rail *pw = s_data->power;

	if (pw->reset_gpiod)
		gpiod_set_value_cansleep(pw->reset_gpiod, 1);
	/* Mainline: >= 500 us after INCK before I2C; be conservative. */
	usleep_range(2000, 3000);
	pw->state = SWITCH_ON;
	return 0;
}

static int imx296_power_off(struct camera_common_data *s_data)
{
	struct camera_common_power_rail *pw = s_data->power;
	int err = 0;

	/* Leave the sensor in standby: the power line may do nothing. */
	imx296_write(s_data, IMX296_CTRL0A, 1, IMX296_CTRL0A_XMSTA, &err);
	imx296_write(s_data, IMX296_CTRL00, 1, IMX296_CTRL00_STANDBY, &err);
	if (pw->reset_gpiod)
		gpiod_set_value_cansleep(pw->reset_gpiod, 0);
	pw->state = SWITCH_OFF;
	return 0;
}

static int imx296_power_get(struct tegracam_device *tc_dev)
{
	struct camera_common_data *s_data = tc_dev->s_data;
	struct camera_common_power_rail *pw = s_data->power;
	struct gpio_desc *gpiod;

	/*
	 * DT "reset-gpios" is the module's CAMx_PWDN line, used as an enable:
	 * driven 1 (high, ACTIVE_HIGH in the overlay) to run, 0 to power down.
	 * These modules ignore it (verified), so it is driven only for modules
	 * that honour it.
	 */
	gpiod = devm_gpiod_get_optional(tc_dev->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(gpiod))
		return dev_err_probe(tc_dev->dev, PTR_ERR(gpiod),
				     "reset-gpios\n");
	pw->reset_gpiod = gpiod;
	pw->state = SWITCH_OFF;
	return 0;
}

static int imx296_power_put(struct tegracam_device *tc_dev)
{
	/* devm-managed */
	return 0;
}

static struct camera_common_pdata *imx296_parse_dt(struct tegracam_device *tc_dev)
{
	struct device *dev = tc_dev->dev;
	struct camera_common_pdata *pdata;

	if (!dev->of_node)
		return NULL;
	pdata = devm_kzalloc(dev, sizeof(*pdata), GFP_KERNEL);
	if (!pdata)
		return NULL;
	/*
	 * No "mclk": the module has its own 54 MHz oscillator. No regulators:
	 * the 3.3 V camera supply is not switched on this carrier.
	 */
	pdata->has_eeprom = false;
	return pdata;
}

/* -------------------------------------------------------------------------
 * Mode and streaming
 */

/*
 * Called by tegracam before every stream start. Puts the sensor in standby
 * and rewrites every register this driver depends on (the init table,
 * window, clocking, GAINDLY, black-level servo off, trigger and strobe off),
 * because registers survive power "off" and driver reloads. Then replays
 * the current frame rate, exposure and gain controls, and clears any group
 * hold left from a previous stream. Only the 1456x1088 mode exists.
 */
static int imx296_set_mode(struct tegracam_device *tc_dev)
{
	struct imx296 *priv = tegracam_get_privdata(tc_dev);
	struct camera_common_data *s_data = tc_dev->s_data;
	s64 ufps, exposure_us, gain;
	unsigned int i;
	u32 vmax;
	int err = 0;

	if (s_data->mode != IMX296_MODE_1456X1088_60FPS)
		return -EINVAL;

	/* Standby while configuring. */
	imx296_write(s_data, IMX296_CTRL0A, 1, IMX296_CTRL0A_XMSTA, &err);
	imx296_write(s_data, IMX296_CTRL00, 1, IMX296_CTRL00_STANDBY, &err);

	for (i = 0; i < ARRAY_SIZE(imx296_init_table); i++)
		imx296_write(s_data, imx296_init_table[i].addr, 1,
			     imx296_init_table[i].val, &err);

	/* Full array, no binning, no flips. */
	imx296_write(s_data, IMX296_FID0_ROI, 1, 0, &err);
	imx296_write(s_data, IMX296_CTRL0D, 1, 0, &err);
	imx296_write(s_data, IMX296_CTRL0E, 1, 0, &err);

	/* Clocking. */
	imx296_write(s_data, IMX296_HMAX, 2, IMX296_HMAX_DEFAULT, &err);
	for (i = 0; i < ARRAY_SIZE(imx296_incksel_54mhz); i++)
		imx296_write(s_data, IMX296_INCKSEL(i), 1,
			     imx296_incksel_54mhz[i], &err);
	imx296_write(s_data, IMX296_GTTABLENUM, 1, 0xc5, &err);
	imx296_write(s_data, IMX296_CTRL418C, 1, IMX296_CTRL418C_54MHZ, &err);

	/*
	 * Gain latched one frame later (GAINDLY 1-frame, the Raspberry Pi
	 * driver's value; mainline uses NONE): it then lands on the same frame
	 * as an SHS1/VMAX change written at the same time. Measured with
	 * imx296_expgain: NONE lands one frame before the exposure change.
	 */
	imx296_write(s_data, IMX296_GAINDLY, 1, IMX296_GAINDLY_1FRAME, &err);
	/*
	 * Black-level servo off (mainline and the RPi driver leave it on). On
	 * our sensors it wanders by 1-10 counts above 24 dB and under-corrects
	 * at high gain; off, black falls with gain predictably, and set_gain
	 * compensates through BLKLEVEL (imx296_dark, 2026-12-20; R23 also
	 * turns it off). BLKLEVEL itself is written by set_gain below.
	 */
	imx296_write(s_data, IMX296_BLKLEVELAUTO, 1, IMX296_BLKLEVELAUTO_OFF,
		     &err);
	imx296_write(s_data, IMX296_PGCTRL, 1, IMX296_PGCTRL_CLKEN, &err);

	/*
	 * Free-running master mode: external trigger and strobe outputs off,
	 * written explicitly because registers survive driver reloads.
	 */
	imx296_write(s_data, IMX296_CTRL0B, 1, 0, &err);
	imx296_write(s_data, IMX296_LOWLAGTRG, 1, 0, &err);
	imx296_write(s_data, IMX296_CTRLTOUT, 1, 0, &err);
	imx296_write(s_data, IMX296_CTRLTRIG, 1, 0, &err);
	imx296_write(s_data, IMX296_PULSE1, 1, 0, &err);
	imx296_write(s_data, IMX296_PULSE2, 1, 0, &err);
	if (err)
		return err;

	/* Current control values (tegracam does not replay them). */
	ufps = imx296_ctrl_value(s_data, TEGRA_CAMERA_CID_FRAME_RATE,
				 IMX296_DEFAULT_UFPS);
	exposure_us = imx296_ctrl_value(s_data, TEGRA_CAMERA_CID_EXPOSURE,
					IMX296_DEFAULT_EXPOSURE_US);
	gain = imx296_ctrl_value(s_data, TEGRA_CAMERA_CID_GAIN, 0);

	vmax = imx296_vmax_for_ufps((u64)ufps, IMX296_HMAX_DEFAULT,
				    IMX296_HEIGHT);
	priv->group_hold = false;	/* A stream never starts held. */
	err = imx296_apply_timing(priv, vmax, exposure_us);
	if (err)
		return err;
	return imx296_set_gain(tc_dev, gain);
}

/*
 * Leave standby, wait 2-5 ms (the same wait as mainline), then start the
 * master sequence (XMSTA = 0): frames follow.
 */
static int imx296_start_streaming(struct tegracam_device *tc_dev)
{
	struct camera_common_data *s_data = tc_dev->s_data;
	int err = 0;

	imx296_write(s_data, IMX296_CTRL00, 1, 0, &err);
	usleep_range(2000, 5000);
	imx296_write(s_data, IMX296_CTRL0A, 1, 0, &err);
	return err;
}

/* Stop the master sequence, then enter standby (the idle state). */
static int imx296_stop_streaming(struct tegracam_device *tc_dev)
{
	struct camera_common_data *s_data = tc_dev->s_data;
	int err = 0;

	imx296_write(s_data, IMX296_CTRL0A, 1, IMX296_CTRL0A_XMSTA, &err);
	imx296_write(s_data, IMX296_CTRL00, 1, IMX296_CTRL00_STANDBY, &err);
	return err;
}

static struct camera_common_sensor_ops imx296_common_ops = {
	.numfrmfmts = ARRAY_SIZE(imx296_frmfmt),
	.frmfmt_table = imx296_frmfmt,
	.power_on = imx296_power_on,
	.power_off = imx296_power_off,
	.write_reg = imx296_write_reg,
	.read_reg = imx296_read_reg,
	.parse_dt = imx296_parse_dt,
	.power_get = imx296_power_get,
	.power_put = imx296_power_put,
	.set_mode = imx296_set_mode,
	.start_streaming = imx296_start_streaming,
	.stop_streaming = imx296_stop_streaming,
};

/* -------------------------------------------------------------------------
 * Probe
 */

/*
 * SENSOR_INFO can only be read out of standby (mainline). Model number is
 * bits 14:6; bit 15 set means mono (IMX296LL).
 */
static int imx296_identify(struct imx296 *priv)
{
	struct camera_common_data *s_data = priv->s_data;
	struct device *dev = s_data->dev;
	u32 info = 0, tmdout = 0;
	s32 temp_mc;
	int err = 0;

	imx296_write(s_data, IMX296_CTRL00, 1, 0, &err);
	if (err)
		return err;
	usleep_range(2000, 5000);

	err = imx296_read(s_data, IMX296_SENSOR_INFO, 2, &info);
	if (!err && ((info >> 6) & 0x1ff) != 296) {
		dev_err(dev, "not an IMX296: SENSOR_INFO 0x%04x\n", info);
		err = -ENODEV;
	}
	if (!err) {
		int e = 0;

		imx296_write(s_data, IMX296_TMDCTRL, 1, IMX296_TMDCTRL_LATCH, &e);
		if (!e)
			e = imx296_read(s_data, IMX296_TMDOUT, 2, &tmdout);
		imx296_write(s_data, IMX296_TMDCTRL, 1, 0, &e);
		temp_mc = imx296_temp_mc(tmdout);
		if (e)
			dev_info(dev, "found IMX296%s (SENSOR_INFO 0x%04x)\n",
				 info & IMX296_SENSOR_INFO_MONO ? "LL" : "LQ",
				 info);
		else
			dev_info(dev, "found IMX296%s (SENSOR_INFO 0x%04x, %s%d.%d C)\n",
				 info & IMX296_SENSOR_INFO_MONO ? "LL" : "LQ",
				 info, temp_mc < 0 ? "-" : "",
				 abs(temp_mc) / 1000, (abs(temp_mc) / 100) % 10);
	}

	{
		int e = 0;

		imx296_write(s_data, IMX296_CTRL00, 1, IMX296_CTRL00_STANDBY, &e);
	}
	return err;
}

static int imx296_board_setup(struct imx296 *priv)
{
	struct camera_common_data *s_data = priv->s_data;
	int err;

	err = imx296_power_on(s_data);
	if (err)
		return err;
	err = imx296_identify(priv);
	imx296_power_off(s_data);
	return err;
}

static int imx296_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	return 0;
}

static const struct v4l2_subdev_internal_ops imx296_subdev_internal_ops = {
	.open = imx296_open,
};

/*
 * tegracam creates its controls with value 0 and then calls
 * v4l2_ctrl_modify_range(), which clamps the current value into range but
 * does not reset it to the default. Gain, exposure and frame rate therefore
 * start at their DT minimum (e.g. 29 us at 1 fps). Start from the DT
 * defaults instead. The sensor is off here, so tegracam only stores them.
 */
static void imx296_ctrl_defaults(struct camera_common_data *s_data)
{
	static const u32 ids[] = {
		TEGRA_CAMERA_CID_GAIN,
		TEGRA_CAMERA_CID_EXPOSURE,
		TEGRA_CAMERA_CID_FRAME_RATE,
	};
	struct v4l2_ctrl *ctrl;
	int i;

	if (!s_data->tegracam_ctrl_hdl)
		return;
	for (i = 0; i < ARRAY_SIZE(ids); i++) {
		ctrl = v4l2_ctrl_find(&s_data->tegracam_ctrl_hdl->ctrl_handler,
				      ids[i]);
		if (ctrl && v4l2_ctrl_s_ctrl_int64(ctrl, ctrl->default_value))
			dev_warn(s_data->dev, "cannot set %s to default\n",
				 ctrl->name);
	}
}

static int imx296_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct tegracam_device *tc_dev;
	struct imx296 *priv;
	int err;

	if (!IS_ENABLED(CONFIG_OF) || !client->dev.of_node)
		return -EINVAL;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	tc_dev = devm_kzalloc(dev, sizeof(*tc_dev), GFP_KERNEL);
	if (!tc_dev)
		return -ENOMEM;

	priv->i2c_client = tc_dev->client = client;
	priv->exposure_us = IMX296_DEFAULT_EXPOSURE_US;
	priv->vmax = imx296_vmax_for_ufps(IMX296_DEFAULT_UFPS,
					  IMX296_HMAX_DEFAULT, IMX296_HEIGHT);
	tc_dev->dev = dev;
	strscpy(tc_dev->name, "imx296", sizeof(tc_dev->name));
	tc_dev->dev_regmap_config = &sensor_regmap_config;
	tc_dev->sensor_ops = &imx296_common_ops;
	tc_dev->v4l2sd_internal_ops = &imx296_subdev_internal_ops;
	tc_dev->tcctrl_ops = &imx296_ctrl_ops;

	err = tegracam_device_register(tc_dev);
	if (err) {
		dev_err(dev, "tegra camera driver registration failed\n");
		return err;
	}
	priv->tc_dev = tc_dev;
	priv->s_data = tc_dev->s_data;
	priv->subdev = &tc_dev->s_data->subdev;
	tegracam_set_privdata(tc_dev, (void *)priv);

	err = imx296_board_setup(priv);
	if (err) {
		tegracam_device_unregister(tc_dev);
		dev_err(dev, "board setup failed\n");
		return err;
	}

	err = tegracam_v4l2subdev_register(tc_dev, true);
	if (err) {
		tegracam_device_unregister(tc_dev);
		dev_err(dev, "tegra camera subdev registration failed\n");
		return err;
	}

	imx296_ctrl_defaults(priv->s_data);

	return 0;
}

static void imx296_remove(struct i2c_client *client)
{
	struct camera_common_data *s_data = to_camera_common_data(&client->dev);
	struct imx296 *priv;

	if (!s_data)
		return;
	priv = (struct imx296 *)s_data->priv;
	tegracam_v4l2subdev_unregister(priv->tc_dev);
	tegracam_device_unregister(priv->tc_dev);
}

static const struct i2c_device_id imx296_id[] = {
	{ "imx296", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, imx296_id);

static struct i2c_driver imx296_i2c_driver = {
	.driver = {
		.name = "nv_imx296",
		.of_match_table = imx296_of_match,
	},
	.probe = imx296_probe,
	.remove = imx296_remove,
	.id_table = imx296_id,
};
module_i2c_driver(imx296_i2c_driver);

MODULE_DESCRIPTION("tegracam driver for Sony IMX296 (Inno-Maker CAM-IMX296Mono-GS)");
MODULE_LICENSE("GPL v2");
