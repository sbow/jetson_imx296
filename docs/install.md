# Installing the IMX296 cameras on a Jetson Orin Nano Super

This page describes the **current working method**. It is updated in the same
change as any change to the driver, overlay or install script. Failed
approaches are recorded in the README's "Device learnings".

Last updated: 2026-12-20. Tested on: Orin Nano Super dev kit (P3768 + P3767-0005),
L4T R39.2.2, kernel 6.8.12-1029-tegra.

## Status

| Step | State |
|---|---|
| Sensors reachable over I2C without a driver | works (both ports; see the mux note below) |
| Kernel module `nv_imx296.ko` | not written yet |
| Device-tree overlay | not written yet |
| Capture with `v4l2-ctl` | not yet |

Until the steps below are complete, there is no way to capture images.

## 1. Check the hardware (no driver, no reboot)

**Prerequisites:** `i2c-tools` and `gpiod` (both on a stock JetPack install),
and your user in the `i2c` and `gpio` groups (`id` lists them; add one with
`sudo usermod -aG i2c,gpio $USER` and log in again).

    tools/imx296_i2c_probe.sh

**What it does:** for each CSI port it selects the carrier's camera I2C mux,
holds the port's enable line high and talks to the sensor on `/dev/i2c-2`:
- it lists the addresses that answer,
- it reads the sensor's identity register,
- it reads the temperature (taking the sensor out of standby briefly),
- it checks the module EEPROM.

Every GPIO line goes back to an input when the script finishes. It changes
nothing persistent.

**Expected output on each port:** addresses `0x1a` (sensor), `0x37` and
`0x50`-`0x53` (EEPROM); `SENSOR_INFO 0xca00: IMX296 LL (mono)`; a temperature
near room or board temperature; `EEPROM 0x50: blank`.

**Known issue:** both ports currently return identical results. It is not yet
known whether the mux isolates the two cameras (see "Device learnings").

## 2. Kernel module

To come: building `kernel/nv_imx296.ko` against the installed headers and
installing it with DKMS.

## 3. Device-tree overlay and boot entry

To come. The install script will add a separate `imx296` boot entry to
`/boot/extlinux/extlinux.conf` and leave the stock `primary` entry untouched,
so you can always boot without the overlay. To choose an entry at boot, use the
serial console (115200 8N1) or a keyboard and monitor.

## 4. Verify capture

To come.
