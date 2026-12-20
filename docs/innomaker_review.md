# Review: Inno-Maker CAM-IMX296 vendor material

What the vendor publishes for the CAM-IMX296Mono-GS, and what it means for
running two of these modules on a Jetson Orin Nano Super.

**Sources reviewed (2026-12-20):**
- [INNO-MAKER/cam-imx296raw-trigger](https://github.com/INNO-MAKER/cam-imx296raw-trigger)
  at its default branch. Read: the README, `CAM-IMX296RAW-UserManual-V202.pdf`
  (all 30 pages, V2.0.2 of 2026-02-04), `i2c-tools-python-eeprom-strobe-trigger/`,
  `imx296.sh`, `imx296-trixie.sh` and `1-4Images/`. Under `FAQ/`: the
  `imx296_trigger` binary (disassembled), the legacy drivers, overlays and
  sample code. Not read: the FCC/CE certificates.
- The manual is vendor copyright. This repo links to it and does not
  redistribute it.

**Overall:** the material targets the Raspberry Pi only. A product image claims
Jetson Orin Nano compatibility, but nothing in the repo is for the Jetson: no
driver, overlay or instructions. The supported Pi path uses the stock
Raspberry Pi kernel driver (`dtoverlay=imx296`), which is the mainline driver.
So mainline `drivers/media/i2c/imx296.c` is the right reference for our driver.

## Findings that change our plan

### 1. INCK is 54 MHz (vendor device tree, not stated anywhere in prose)
- The legacy overlay `vc_mipi_imx296.dtbo` defines the `inck` fixed-clock as
  `0x337f980` = 54,000,000 Hz. The current README uses the stock Pi
  `imx296` overlay, which also sets 54 MHz. Neither the manual nor the README
  mentions the clock.
- The legacy overlay also gives 1 data lane and
  `link-frequencies = 1188000000`.
- **For us:** use the mainline 54 MHz PLL values (INCKSEL
  `b0 0f b0 0c`, CTRL418C 168) and a 54 MHz `fixed-clock` in the overlay.

### 2. External trigger polarity: the line must idle HIGH
The schematic on manual pp. 13 and 15 shows J3 TRIG+ → 200 Ω (R4) → the LED of
a PS2901-1 optocoupler, returning to TRIG−. The transistor's collector is on
DOVDD and its emitter drives the sensor's trigger input (labelled `FSIN`),
which has a 10 kΩ pull-down (R5).
- The sensor input therefore follows TRIG+ without inversion: TRIG+ high
  pulls it high, and TRIG+ open or low leaves it low.
- Exposure equals the **low** pulse width + 14.26 µs (manual p. 18, also
  `1-4Images/Signal.jpg`), and the frame rate equals the pulse rate.
- **Consequence:** in trigger mode TRIG+ has to sit high between frames,
  drawing about 10 mA through the opto LED at 3.3 V. If it is left unconnected,
  the sensor input stays low, so no exposure ever ends. The vendor scripts
  match this: GPIO 23 is held high for 2 s, then low for 3.3 ms.
- The vendor's own wiring examples drive the input from 3.3 V GPIO: a Pi pin,
  and a Pi Pico GP28 (`1-4Images/Conection.png`).
- **[open]** for the Jetson: can a 40-pin header pin source about 10 mA
  continuously? If not, use a transistor or buffer stage.

### 3. The trigger register sequence (verified by disassembling `imx296_trigger`)
`imx296_trigger <bus> <0|1>` opens the bus with `I2C_SLAVE_FORCE` (ioctl
0x706), which writes past a bound kernel driver. It then writes:

| Step | Reg | On | Off | Mainline name |
|---|---|---|---|---|
| 1 | 0x300A | 0x01 | 0x01 | CTRL0A.XMSTA = 1 (master operation stop) |
| 2 | 0x3000 | 0x01 | 0x01 | CTRL00.STANDBY = 1 |
| 3 | 0x3000 | 0x00 | 0x00 | CTRL00.STANDBY = 0 |
| 4 | 0x300B | 0x01 | 0x00 | CTRL0B.TRIGEN |
| 5 | 0x30AE | 0x01 | 0x00 | LOWLAGTRG.FAST |
| 6 | 0x300A | 0x00 | 0x00 | CTRL0A.XMSTA = 0 (master operation start) |

`i2c.py` copies this sequence, but its comments are guesses: it calls 0x300A
"register hold" (mainline's register hold is CTRL08 at 0x3008) and 0x30AE
"external trigger enable". The mainline names above are the ones to trust.

The sequence leaves the sensor out of standby and in master operation. In
other words, it starts the sensor from outside the driver.

**For us:** on the Pi this only works because `dtoverlay=imx296,always-on`
keeps the sensor powered, so that registers written outside the driver
survive. A tegracam driver powers the sensor off when it is not streaming and
rewrites the whole configuration at stream-on, so out-of-band I2C pokes would
be lost or overwritten. Trigger mode (TRIGEN + LOWLAGTRG) belongs in our
driver as a V4L2 control applied during stream-on.

### 4. Capture timeouts in trigger mode
The vendor raises libcamera's frame timeout to 60 s
(`camera_timeout_value_ms: 60000`, manual pp. 20-21), because in trigger mode
frames arrive only when pulsed. **[open]** The Tegra VI capture path has its own
timeouts. Find out how slow a trigger rate it tolerates before it reports
errors or resets the channel.

### 5. Strobe output: a free timing reference for characterization
The strobe registers in manual §5.3 match the mainline register map exactly:

| Reg | Value | Mainline meaning |
|---|---|---|
| 0x3026 | 0x0F | CTRLTOUT: TOUT1SEL = pulse, TOUT2SEL = pulse |
| 0x3029 | 0x21 | CTRLTRIG: TOUT1 = PULSE1, TOUT2 = PULSE2 |
| 0x306D | 0x01 normal / 0x02 trigger | PULSE1: EN_NOR / EN_TRIG, active high |
| 0x3079 | 0x09 normal / 0x0A trigger | PULSE2: EN_NOR / EN_TRIG (bit 3 fixed 1) |
| 0x3070-72 / 0x307C-7E | 0 | PULSE1_UP / PULSE2_UP (20-bit, lines from a reference point) |
| 0x3074-76 / 0x3080-82 | 0x00012C | PULSE1_DN / PULSE2_DN: 300 lines ≈ 4.44 ms |

J2 is an open-collector optocoupler output: STROBE+ is the collector and
STROBE− the emitter, rated 50 mA maximum. The manual names it both TLP281 and
PS2901-1.
- **For us:** wire STROBE+ to a 3.3 V pull-up and a 40-pin GPIO, and STROBE−
  to GND. The kernel then timestamps every strobe edge (GPIO character-device
  events), so each camera reports its own frame timing.
- That gives exposure-to-buffer latency and the offset and drift between the
  two free-running cameras directly, with no trigger wiring and no LED rig.
- **[open]** The "reference point" for PULSE_UP/DN is undocumented, so it must
  be calibrated against exposure. Optocoupler switching times (µs to tens of
  µs, depending on the pull-up) bound the resolution.
- The PULSE registers would also need to be driver controls, for the same
  reason as trigger mode.

### 6. Module pinout (15-pin J1, manual p. 5)
- Pin 11 is CAM_IO0 "Power Enable" and pin 12 is CAM_IO1 "LED Indicator".
- Both MIPI data lanes D0 and D1 are on the connector, but the IMX296 uses
  one lane.
- This bears on our bring-up finding that the sensor keeps answering with the
  port enable line held low. **[open]** The manual has no power-section
  schematic, so it can't settle whether pin 11 actually gates the regulators.

### 7. The device at 0x37 is on the module
The manual's own `i2cdetect` on a Pi 5 camera bus shows `0x37` next to the
sensor (`UU` at 0x1a) and the EEPROM at 0x50-0x53 (p. 29). On a Pi 5, each CSI
port has a dedicated I2C bus, so 0x37 belongs to the module, not to our
carrier. It is not documented.

### 8. EEPROM: blank by design, usable for our own data
The FT24C08A is 4 × 256 B at 0x50-0x53, ships blank (the manual's example
reads 0xff), and the vendor treats it as user storage. **Option:** store a
module ID and our calibration (intrinsics, measured noise or offsets) in it, so
calibration travels with the camera. Write only after backing up, and only once
the I2C isolation question is solved: if both modules share the bus, one write
lands in both EEPROMs.

### 9. Lens and optics (manual pp. 6-9)
- M12 mount, f = 2.8 mm, F2.2. Field of view is 148° diagonal on the drawing
  (140° on the cover page), TV distortion < −17%.
- **No IR-cut filter on the mono version.** Infrared illumination works, but
  so does IR contamination from sunlight and incandescent light.
- **For characterization:** calibrate with a wide-angle or fisheye model, not
  plain Brown-Conrady.
- The manual gives the pixel size as 3.4 µm. Sony's figure is 3.45 µm (active
  area 5.02 × 3.75 mm), which is what the overlay's `physical_w/h` uses.

### 10. Legacy material (FAQ/Old_Manual)
- **Drivers:** `vc_mipi_imx296.ko`, built for Pi kernels 5.4, 5.10 and 6.1, is
  a renamed derivative of the mainline driver. Its symbols include
  `imx296_clk_params`, `imx296_init_table` and "invalid device model".
  `imx296-i2c.ko` binds an "inno,imx296-i2c" device at 0x64 (named atsha204
  in the overlay), which our modules don't have. GPL binaries ship without
  source. Nothing here is usable on the Jetson.
- **Sample code:** a V4L2 capture tool fixed at 1280×800 (not an IMX296 size)
  and OpenCV demos. `demo2.py` shifts frames `<< 6`, so the Pi delivers Y10 as
  16-bit, LSB-aligned. **[open]** The Tegra VI memory layout for RAW10 has to be
  checked separately (Phase 4).

## Not covered by the vendor
Jetson support of any kind; I2C muxing (each Pi port has its own bus); frame
timestamps; latency; noise or sensitivity figures; and dual-camera
synchronisation beyond "wire both trigger inputs to one pulse".
