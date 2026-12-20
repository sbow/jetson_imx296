# CAM-IMX296Mono-GS (CAM-IMX296RAW) — Jetson Orin Nano Super Bring-Up Guide

Consolidated documentation, register specs, Device Tree overlay, deployment steps, and debugging guide for bringing up the **Inno-Maker CAM-IMX296Mono-GS / CAM-IMX296RAW** (Sony **IMX296LLR** 1.58MP monochrome global shutter sensor) on an **NVIDIA Jetson Orin Nano Super** (JetPack 6.x / L4T 36.x).

---

## 1. Primary Documentation & Source Repositories

* **Inno-Maker Official Repository (`CAM-IMX296RAW` / `CAM-IMX296Mono-GS`):**
  * [github.com/INNO-MAKER/cam-imx296raw-trigger](https://github.com/INNO-MAKER/cam-imx296raw-trigger)
  * Includes `CAM-IMX296RAW-UserManual-V202.pdf`, connection diagrams (`1-4Images/`), and Python I2C tools (`i2c-tools-python-eeprom-strobe-trigger/i2c.py`) for toggling external trigger mode, strobe output, and reading the on-board `FT24C08A` EEPROM.
* **Inno-Maker User Manual (Web Mirror):**
  * [Manuals.plus — Inno IMX296 Sensor Module User Manual](https://manuals.plus/inno/imx296-sensor-module-manual) (pinouts, trigger pulse timing math, and I2C register behavior).
* **Jetson Orin Nano Tegracam IMX296 Reference Port (JetPack 6 / L4T 36.x):**
  * [github.com/peclatj/jetson-orin-nano-devkit-imx296-rpi-global-shutter](https://github.com/peclatj/jetson-orin-nano-devkit-imx296-rpi-global-shutter)
  * Built on NVIDIA's `tegracam_core` framework for the Orin Nano DevKit carrier (`P3768`). Auto-detects monochrome `IMX296LL` vs. color `IMX296LQ` via the `SENSOR_INFO` register and includes `.dtbo` overlays for `CAM0` (`-A`), `CAM1` (`-C`), and dual-camera setups.
* **Mainline Linux V4L2 Sensor Reference:**
  * [drivers/media/i2c/imx296.c](https://github.com/raspberrypi/linux/blob/rpi-6.6.y/drivers/media/i2c/imx296.c) (upstream reference for PLL clock trees, `HMAX`/`VMAX` calculations, and `SHS1` exposure math).

---

## 2. Key Hardware & Register Specs

| Parameter | Value / Details | Jetson Driver / DTS Relevance |
| :--- | :--- | :--- |
| **Sensor** | Sony **IMX296LLR** (Monochrome Global Shutter) | 1456×1088 native array (`3.45 µm` pixel pitch, 1/2.9" optical format). |
| **MIPI CSI-2 Lanes** | **1-lane** D-PHY | Set `num_lanes = "1"` and `bus-width = <1>` across sensor, NVCSI, and VI bindings. |
| **I2C Slave Address** | `0x1a` (7-bit) | Standard Sony IMX296 address (`FT24C08A` EEPROM typically sits at `0x50`–`0x53`). |
| **Output Format** | **RAW10** (`Y10` / `MEDIA_BUS_FMT_Y10_1X10`) | 10-bit monochrome; up to **60 fps** at `1456×1088` (or **90 fps** cropped at `1280×720`). |
| **External Clock (`INCK`)** | **54 MHz** on Inno-Maker modules (see README learnings; this guide originally said 37.125 MHz) | Verify the crystal marking on the PCB; PLL `INCKSEL` registers must match this clock. |
| **Exposure & Trigger Timing** | Minimum exposure `~30 µs` (`14.26 µs` readout overhead) | In external trigger mode (`XTR` / `Trig+`, `Trig−`), total exposure = low pulse width + `14.26 µs`. |

---

## 3. Critical Jetson Orin Nano Super Bring-Up Notes

1. **1-Lane MIPI Configuration:** Copying a 2-lane overlay (such as IMX219/IMX477) will cause NVCSI to wait for a second data lane and fail with `CHANSEL_NOMATCH` / `PXL_SOF` syncpt timeouts. Verify `num_lanes = "1"` is set on the sensor mode node, `csi_in`, `csi_out`, and `vi_in`.
2. **Verify On-Board Crystal (`INCK`):** Raspberry Pi GS camera clones typically use a **37.125 MHz** crystal oscillator. Define a matching `fixed-clock` node in your `.dtsi` so the driver doesn't fail waiting on Tegra `EXTPERIPH`.
3. **15-Pin to 22-Pin Ribbon & `XCLR` Reset:** `CAM-IMX296RAW` uses a 15-pin 1.0 mm pitch connector (`J1`), so you need a 15-to-22 pin ribbon cable for the Orin Nano Super's `CAM0`/`CAM1` ports. Confirm `reset-gpios` pulls `XCLR` high during `power_on()` before probing `0x1a`.
4. **Monochrome `Y10` vs. `nvarguscamerasrc`:** Because the `IMX296LLR` has no Bayer CFA, capture directly via V4L2 (`v4l2-ctl` or GStreamer `v4l2src` / `nvv4l2camerasrc`) with `Y10` format to get clean 10-bit grayscale frames without debayering artifacts.

---

## 4. Starter Device Tree Overlay (`.dts`) for `CAM0` (`1456×1088` `Y10`, 1-Lane)

> Save as `tegra234-p3767-camera-imx296-cam0.dts`. Adjust `i2c@0` / `cam_i2cmux`, `port-index`, and `reset-gpios` if wiring to `CAM1` instead of `CAM0`.

```dts
/dts-v1/;
/plugin/;

/ {
    overlay-name = "IMX296 Mono GS CAM0";
    jetson-header-name = "Jetson 24pin CSI Connector";
    compatible = "nvidia,p3768-0000+p3767-0000\0nvidia,p3768-0000+p3767-0001\0nvidia,p3768-0000+p3767-0003\0nvidia,p3768-0000+p3767-0004\0nvidia,p3768-0000+p3767-0005";

    fragment@0 {
        target-path = "/bus@0/cam_i2cmux/i2c@0";
        __overlay__ {
            #address-cells = <1>;
            #size-cells = <0>;
            status = "okay";

            imx296_a@1a {
                compatible = "sony,imx296";
                reg = <0x1a>;
                devnode = "video0";

                physical_w = "5.02";
                physical_h = "3.75";
                sensor_model = "imx296";

                use_sensor_mode_id = "true";
                reset-gpios = <&gpio TEGRA234_MAIN_GPIO(H, 6) GPIO_ACTIVE_HIGH>;

                clocks = <&imx296_clk>;
                clock-names = "inck";

                mode0 { /* IMX296_MODE_1456x1088_60FPS */
                    mclk_khz = "37125";
                    num_lanes = "1";
                    tegra_sinterface = "serial_a";
                    phy_mode = "DPHY";
                    discontinuous_clk = "no";
                    dpcm_enable = "false";
                    cil_settletime = "0";
                    lane_polarity = "6";

                    active_w = "1456";
                    active_h = "1088";
                    mode_type = "raw";
                    pixel_phase = "y10";
                    csi_pixel_bit_depth = "10";
                    readout_orientation = "0";
                    line_length = "1550";
                    inherent_gain = "1";
                    mclk_multiplier = "20";
                    pix_clk_hz = "118800000";

                    gain_factor = "10";
                    framerate_factor = "1000000";
                    exposure_factor = "1000000";
                    min_gain_val = "0";
                    max_gain_val = "480";
                    step_gain_val = "1";
                    default_gain = "0";
                    min_hdr_ratio = "1";
                    max_hdr_ratio = "1";
                    min_framerate = "1000000";   /* 1 fps */
                    max_framerate = "60000000";  /* 60 fps */
                    step_framerate = "1";
                    default_framerate = "60000000";
                    min_exp_time = "30";         /* 30 us */
                    max_exp_time = "16600";      /* ~16.6 ms */
                    step_exp_time = "1";
                    default_exp_time = "10000";  /* 10 ms */

                    embedded_metadata_height = "0";
                };

                ports {
                    #address-cells = <1>;
                    #size-cells = <0>;
                    port@0 {
                        reg = <0>;
                        imx296_out0: endpoint {
                            port-index = <0>;
                            bus-width = <1>;
                            remote-endpoint = <&imx296_csi_in0>;
                        };
                    };
                };
            };
        };
    };

    fragment@1 {
        target-path = "/";
        __overlay__ {
            imx296_clk: imx296_fixed_clock {
                compatible = "fixed-clock";
                #clock-cells = <0>;
                clock-frequency = <37125000>;
            };
        };
    };

    fragment@2 {
        target-path = "/bus@0/host1x@13e00000/nvcsi@15a00000/channel@0/ports/port@0";
        __overlay__ {
            imx296_csi_in0: endpoint@0 {
                port-index = <0>;
                bus-width = <1>;
                remote-endpoint = <&imx296_out0>;
            };
        };
    };
};