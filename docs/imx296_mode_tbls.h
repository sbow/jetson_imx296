/* Minimal mode table skeleton for 1456x1088 RAW10 @ 60 fps (37.125 MHz INCK).
 * Verify exact register values against drivers/media/i2c/imx296.c for your
 * module's oscillator frequency. */
static const struct reg_8 imx296_1456x1088_60fps[] = {
    { 0x3000, 0x01 }, /* STANDBY = 1 (stop streaming before config) */
    { 0x3005, 0xF0 }, /* CTRL00 */
    { 0x3007, 0x00 }, /* WINMODE: full 1456x1088 */
    { 0x3009, 0x02 }, /* EXPOS / HMAX mode */
    { 0x300A, 0xF0 }, /* VMAX_L (example frame length) */
    { 0x300B, 0x04 }, /* VMAX_M */
    { 0x300C, 0x00 }, /* VMAX_H */
    { 0x3010, 0x00 }, /* HMAX_L */
    { 0x3011, 0x06 }, /* HMAX_H */
    { IMX296_TABLE_END, 0x00 }
};

static const struct camera_common_frmfmt imx296_frmfmt[] = {
    { { 1456, 1088 }, imx296_60fps, 1, 0, IMX296_MODE_1456x1088_60FPS },
};