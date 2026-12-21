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
| Kernel module `nv_imx296.ko` | loads and probes both sensors (verified 2026-12-20) |
| Device-tree overlay | boots from the `imx296` entry; `primary` still boots stock (verified 2026-12-20) |
| Install script, boot entry | run on `/boot`, reinstalled once over itself; `--remove`, reboot to stock, `--default` reinstall, reboot to cameras with no menu input (verified 2026-12-20) |
| Capture with `v4l2-ctl` | 1456x1088 RAW10 at 60.00 fps on each camera, and on both at once, no drops (verified 2026-12-20) |
| `libimx296`, `imx296_stream`, `ctest -L hw` | pass on both cameras (verified 2026-12-20) |

Not done yet: DKMS packaging.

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

    sudo setup/install.sh --default    # recommended: boot "imx296" by default
    sudo setup/install.sh              # or: add the entry, "primary" stays the default

With `--default` the board boots the cameras with no input at the boot menu;
"primary kernel" stays in the menu as the fallback. Without it, the
`imx296` entry has to be picked in the menu at every boot.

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
Jetson's RXD, pin 4 its TXD; carrier spec SP-11324-001, table 3-4). The default entry boots when the timeout runs out. Pick "primary kernel" to
boot without the overlay, or "IMX296 cameras" if it is not the default.

**Rolling back:**
- One boot: pick "primary kernel" in the menu.
- For good: `sudo setup/install.sh --remove` deletes the entry, the overlay
  and the module, sets `DEFAULT primary`, and runs `depmod`. It leaves
  `extlinux.conf` exactly as it was before the install. The backup from step
  4 stays in `/boot/extlinux/` in case it is needed.
- Verified 2026-12-20 on the real `/boot`: after `--remove`, `extlinux.conf`
  was byte-identical to the backup, and the reboot came up stock (no
  `tegra-camera-platform` node, no `nv_imx296`, no camera video nodes).
  `sudo setup/install.sh --default` and a reboot with no menu input then
  brought both cameras back, and `ctest -L hw` passed.

DKMS packaging, so the module is rebuilt after kernel updates, is to come.
Until then, rerun steps 2 and 3 after a JetPack or kernel update.

**Updating the driver** (after a `git pull` that changes `kernel/`), without
a reboot:

    make -C kernel && sudo setup/install.sh   # rebuild, copy, depmod; the boot entry is rewritten unchanged
    sudo rmmod nv_imx296 && sudo modprobe nv_imx296
    sudo dmesg | tail                         # both sensors "found IMX296LL" and "bound"

Stop every camera client first (our tools, `v4l2-ctl`, GStreamer, Argus
applications): [R23](../README.md#resources) reports a kernel panic when the module is removed
while an Argus client is running. An idle `nvargus-daemon` was fine here.
After a reload the `/dev/videoN` numbers can change (CAM0 moved from
video2 to video5); the tools find the cameras by port. Rebooting into the
`imx296` entry works too. (Reload verified 2026-12-20; `install.sh` over an
existing install verified earlier.) The 2026-12-20 driver adds group hold
and GAINDLY 1-frame, so gain and exposure written together land on the same
frame; `ctest -L hw` checks it.

## 4. Verify (after booting the `imx296` entry)

**Prerequisite:** `sudo apt install v4l-utils` (for `v4l2-ctl`).

    sudo dmesg | grep -i imx296

shows one line per camera:

    nv_imx296 10-001a: found IMX296LL (SENSOR_INFO 0xca00, 41.7 C)
    nv_imx296 9-001a: found IMX296LL (SENSOR_INFO 0xca00, 41.1 C)

`10-001a` is CAM0 (I2C mux channel 0) and `9-001a` is CAM1 (channel 1).
Lines saying "Fixed dependency cycle(s)" are normal for camera graphs, and
"module verification failed ... tainting kernel" is expected for an unsigned
out-of-tree module.

    v4l2-ctl --list-devices

lists two `vi-output, nv_imx296 ...` devices. **Their `/dev/videoN` numbers
change between boots** (USB cameras such as a RealSense can take numbers
before or after them), so find them by name:

    for v in /sys/class/video4linux/video*; do echo "$v: $(cat $v/name)"; done
    # vi-output, nv_imx296 10-001a  -> CAM0
    # vi-output, nv_imx296 9-001a   -> CAM1

Capture 120 frames from one camera (replace N):

    v4l2-ctl -d /dev/videoN --set-ctrl preferred_stride=2944 \
        --set-fmt-video=width=1456,height=1088,pixelformat=RG10 \
        --stream-mmap --stream-count=120 --stream-to=frames.raw

It reports 60.00 fps. Notes on the data:

- **Set `preferred_stride=2944`.** With the default stride (2912 bytes, not a
  multiple of 64) VI silently leaves the last 16 pixels of every odd row as
  0, with no error flag. With 2944 the frame is complete; each row is 1472
  pixels in memory, of which the first 1456 are image.
- **Pixel format.** The device says `RG10` (Bayer) because NVIDIA's framework
  has no mono format; the data is mono. Each pixel is a 16-bit little-endian
  word holding the 10-bit value in the top bits, with the low 6 bits a copy
  of its top 6 bits: `word = (v << 6) | (v >> 4)`. Recover it with
  `v = word >> 6`. The black level is about 60.
- **Defaults** are gain 0, exposure 10000 us and 60 fps. Change them with
  `--set-ctrl gain=...,exposure=...,frame_rate=...` (gain in 0.1 dB,
  exposure in us, frame rate in fps x 10^6).

The repo's tools do the same without the stride and naming details (build
them with `./init.sh` first):

    build/imx296_info                    # cameras, ports, nodes, format, controls
    build/imx296_stream --seconds 10     # both cameras: fps, jitter, drops, latency
    ctest --test-dir build -L hw --output-on-failure   # hardware smoke test

`imx296_stream` should report about 60.00 fps per camera with
`dropped 0, missed 0, VI errors 0`.

If frames time out or come back flagged as errors, run

    sudo tools/imx296_capture_debug.sh /dev/videoN debug.txt

It enables NVIDIA's capture firmware trace, tries a short capture, and saves
the trace and kernel log. A line like `corr_err: discarding frame ...,
err_data N` gives the reason as a bit mask; the bits are the
`CAPTURE_VI_ENGINE_STATUS_*` values in
`/usr/src/nvidia/nvidia-public/include/soc/tegra/camrtc-capture.h`.

