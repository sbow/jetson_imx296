# Installing the IMX296 cameras on a Jetson Orin Nano Super

This page describes the **current working method**. It is updated in the same
change as any change to the driver, overlay or install script. Failed
approaches are recorded in the README's "Device learnings".

Last updated: 2026-12-20. Tested on: Orin Nano Super dev kit (P3768 + P3767-0005),
L4T R39.2.2, kernel 6.8.12-1029-tegra.

## Status

| Step | State |
|---|---|
| Sensors reachable over I2C without a driver | works on both ports, isolated by the mux (verified 2026-12-20) |
| Kernel module `nv_imx296.ko` | builds against the installed headers; not yet loaded on hardware |
| Device-tree overlay | builds, and applies cleanly to this board's device tree offline (`fdtoverlay`); not yet booted |
| Install script, boot entry | tested on a copy of `extlinux.conf`; not yet run on `/boot` |
| Capture with `v4l2-ctl` | not yet |

Steps 2 to 4 are written but **not yet tested on hardware**. Expect changes
after the first boot.

## 1. Check the hardware (no driver, no reboot)

**Prerequisites:** `i2c-tools` and `gpiod` (both on a stock JetPack install),
and your user in the `i2c` and `gpio` groups (`id` lists them; add one with
`sudo usermod -aG i2c,gpio $USER` and log in again).

    tools/imx296_i2c_probe.sh

**What it does:** for each CSI port it switches the carrier's camera I2C mux
(AON GPIO PCC.03: low = CAM0, high = CAM1) and talks to the sensor on
`/dev/i2c-2`:
- it lists the addresses that answer,
- it reads the sensor's identity register,
- it reads the temperature (taking the sensor out of standby briefly),
- it checks the module EEPROM.

It changes nothing persistent, and leaves the mux select as it found it: an
output driven low (CAM0), as the boot firmware sets it.

**Expected output on each port:** addresses `0x1a` (sensor), `0x37` and
`0x50`-`0x53` (EEPROM); `SENSOR_INFO 0xca00: IMX296 LL (mono)`; a temperature
near room or board temperature; `EEPROM 0x50: blank`.

A port with no camera reports `addresses: none`.

This check needs the stock boot (`primary`). With the overlay active, the
kernel's I2C mux driver owns PCC.03 and the sensor driver owns address 0x1a,
so the script cannot switch the mux. Use the driver's log (step 4) instead.

## 2. Build the module and the overlay (no root, no reboot)

**Prerequisites:** the kernel headers and NVIDIA's OOT module headers. JetPack
installs both (`nvidia-l4t-kernel-headers`, `nvidia-l4t-kernel-oot-headers`):
`/lib/modules/$(uname -r)/build` and `/usr/src/nvidia/nvidia-public` must exist.
Also `make`, `gcc`, `cpp`, `dtc` and `fdtoverlay` (`device-tree-compiler`).

    make -C kernel
    dt/build.sh

**What it does:**
- `make -C kernel` builds `kernel/nv_imx296.ko` for the running kernel. It
  links against NVIDIA's `tegra-camera` module using
  `/usr/src/nvidia/nvidia-public/Module.symvers`. NVIDIA's camera headers
  include a build-generated `nvidia/conftest.h` that JetPack does not ship, so
  the build uses our stand-in, `kernel/include/nvidia/conftest.h`. Its two
  settings must match how NVIDIA built `tegra-camera.ko`; the file says how to
  re-check them after a JetPack update.
- `dt/build.sh` runs the C preprocessor (for the GPIO macros) and `dtc -@` on
  `dt/tegra234-p3767-camera-p3768-imx296-dual.dts`, producing the `.dtbo`.

**Expected:** `kernel/nv_imx296.ko` with no compiler warnings, and
`modinfo -F vermagic kernel/nv_imx296.ko` starting with `uname -r`;
`built .../tegra234-p3767-camera-p3768-imx296-dual.dtbo`.
The line "warning: the compiler differs from the one used to build the
kernel" is expected (Ubuntu's gcc 13.3 vs the kernel's 13.2) and harmless.

**What the overlay sets up** (derived from NVIDIA's dual IMX219 overlay for this
board, `/boot/tegra234-p3767-camera-p3768-imx219-dual.dtbo`):
- the camera I2C mux (`i2c-mux-gpio`, select PCC.03) with one IMX296 at `0x1a`
  on each channel;
- CAM0 on NVCSI `serial_b`, CAM1 on `serial_c`, **1 data lane** each;
- RAW10, 1456x1088, declared as Bayer RGGB because NVIDIA's camera framework
  has no mono format (the data on the CSI link is identical);
- control ranges: gain 0..480 (tenths of a dB), exposure 29..1000000 us,
  frame rate 1..60 fps.

## 3. Install the module and the boot entry (root, then reboot)

    sudo setup/install.sh              # "primary" stays the default
    sudo setup/install.sh --default    # or: boot "imx296" by default

**What it does:**
1. Checks the module matches the running kernel and that the overlay applies
   to the base device tree (`fdtoverlay`), before touching `/boot`.
2. Copies the module to `/lib/modules/$(uname -r)/updates/drivers/media/i2c/`
   (next to NVIDIA's camera modules) and runs `depmod`. The module loads
   automatically only when the device tree has an IMX296 node, so it does
   nothing under the stock boot.
3. Copies the overlay to `/boot/tegra234-p3767-camera-p3768-imx296-dual.dtbo`.
4. Saves `/boot/extlinux/extlinux.conf` once, as
   `extlinux.conf.imx296-backup`.
5. Adds a boot entry `LABEL imx296`: a copy of the `primary` entry's `LINUX`,
   `INITRD` and `APPEND` lines, plus
   `FDT /boot/dtb/kernel_tegra234-p3768-0000+p3767-0005-nv-super.dtb` and
   `OVERLAYS /boot/tegra234-p3767-camera-p3768-imx296-dual.dtbo`. This is the
   same form `jetson-io` uses. The `primary` entry is not changed.
6. With `--default`, sets `DEFAULT imx296`.

Running it again replaces the entry rather than adding a second one.

**Choosing the entry at boot:** the boot menu waits 30 s
(`TIMEOUT 30`). Use a keyboard and monitor, or the debug serial console
(115200 8N1, a 3.3 V USB-UART adapter on button header J14: pin 3 is the
Jetson's RXD, pin 4 its TXD; carrier spec SP-11324-001, table 3-4). Pick "IMX296 cameras" to test, or
"primary kernel" to boot without the overlay.

**Rolling back:**
- One boot: pick "primary kernel" in the menu.
- For good: `sudo setup/install.sh --remove` deletes the entry, the overlay
  and the module, sets `DEFAULT primary`, and runs `depmod`. It leaves
  `extlinux.conf` exactly as it was before the install. The backup from step
  4 stays in `/boot/extlinux/` in case it is needed.

DKMS packaging, so the module is rebuilt after kernel updates, is to come.
Until then, rerun steps 2 and 3 after a JetPack or kernel update.

## 4. Verify (after booting the `imx296` entry)

**Prerequisite:** `sudo apt install v4l-utils` (for `v4l2-ctl`).

Expected results, to be confirmed on the first boot:

    sudo dmesg | grep -i imx296

should show one `found IMX296LL (SENSOR_INFO 0xca00, ...)` line per camera.

    v4l2-ctl --list-devices

should list two `vi-output, imx296 ...` entries. Their `/dev/videoN` numbers
come after any USB cameras, so find them by name rather than by number.

    v4l2-ctl -d /dev/videoN --list-formats-ext
    v4l2-ctl -d /dev/videoN --set-fmt-video=width=1456,height=1088,pixelformat=RG10 \
        --set-ctrl bypass_mode=0 --stream-mmap --stream-count=120

The last command should report about 60 fps. Each pixel arrives as RAW10 in a
16-bit container; the exact bit alignment is still to be measured.
