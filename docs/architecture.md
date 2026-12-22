# Architecture

Six diagrams of how the pieces fit: the hardware, the frame path, camera
discovery, install and boot, control timing, and the two-camera phase lock.
Why things are this way is in the [ADRs](adr/README.md); the measurements
behind them are in [learnings](learnings.md). Values marked "observed" were
seen on our system but are assigned at boot and may differ.

## D1 Hardware topology

Both sensors sit at I2C address 0x1a behind NVIDIA's camera I2C mux, which a
GPIO switches between the two connectors. Linux gives each mux channel its own
bus at boot; on our system channel 0 (CAM0) became bus 10 and channel 1
(CAM1) bus 9, which is why the driver logs `10-001a` and `9-001a`. Software
must take the port from the channel, not the bus number
([0010](adr/0010-find-cameras-by-name-and-mux-port.md)). Each sensor uses one
CSI-2 lane; the enable lines are wired but the modules ignore them
([0006](adr/0006-stream-start-rewrites-every-register.md)). Sources: the
[overlay](../dt/tegra234-p3767-camera-p3768-imx296-dual.dts) and the learnings
under [Board and device tree](learnings.md#board-and-device-tree),
[Bring-up on hardware](learnings.md#bring-up-on-hardware-driver--overlay) and
[I2C, from userspace](learnings.md#i2c-from-userspace-without-a-driver).

```mermaid
flowchart LR
    subgraph JET["Jetson Orin Nano Super: P3767-0005 module on P3768 carrier"]
        I2C["cam_i2c: i2c@3180000, /dev/i2c-2, 400 kHz"]
        SEL["mux select: AON GPIO PCC.03, low = CAM0"]
        MUX["cam_i2cmux: i2c-mux-gpio"]
        CH0["channel i2c@0: Linux bus 10 (observed)"]
        CH1["channel i2c@1: Linux bus 9 (observed)"]
        CSIB["NVCSI serial_b, port-index 1, lane_polarity 6"]
        CSIC["NVCSI serial_c, port-index 2"]
        VI["VI capture channels 0 and 1"]
        EN0["PH.06, DT reset-gpios"]
        EN1["PAC.00, DT reset-gpios"]
    end
    subgraph CAM0["CAM0: connector J20"]
        S0["IMX296LL at 0x1a, also 0x37 and EEPROM 0x50-0x53"]
    end
    subgraph CAM1["CAM1: connector J21"]
        S1["IMX296LL at 0x1a, also 0x37 and EEPROM 0x50-0x53"]
    end
    I2C --> MUX
    SEL -.-> MUX
    MUX --> CH0 --> S0
    MUX --> CH1 --> S1
    S0 == "CSI-2 D-PHY, 1 lane, 1188 Mbps, non-continuous clock" ==> CSIB
    S1 == "CSI-2 D-PHY, 1 lane, 1188 Mbps, non-continuous clock" ==> CSIC
    CSIB --> VI
    CSIC --> VI
    EN0 -. "ignored by the module" .-> S0
    EN1 -. "ignored by the module" .-> S1
```

## D2 Frame path and software stack

Frames go from the sensor over CSI-2 through NVIDIA's NVCSI and VI (driven by
the camera RTCPU firmware) to a V4L2 video node, all inside NVIDIA's prebuilt
`tegra-camera.ko` ([0001](adr/0001-plug-into-tegra-camera-via-tegracam.md)).
Our `nv_imx296.ko` only programs the sensor over I2C and gives VI the mode
properties from the device tree through tegracam. The node reports RG10
([0002](adr/0002-declare-mono-as-raw10-bayer-rggb.md)); `libimx296` captures
into USERPTR buffers ([0008](adr/0008-userptr-into-host-memory.md)) and hands
frames out raw ([0007](adr/0007-hand-out-raw-frames.md)). Code:
[`kernel/nv_imx296.c`](../kernel/nv_imx296.c),
[`src/jetson_imx296/imx296/camera.h`](../src/jetson_imx296/imx296/camera.h).

```mermaid
flowchart TB
    SENSOR["IMX296LL sensor"]
    subgraph TC["tegra-camera.ko: NVIDIA, prebuilt, unmodified"]
        NVCSI["NVCSI"]
        VI["VI and camera RTCPU firmware"]
        TCAM["tegracam and camera_common framework"]
        NODE["V4L2 /dev/videoN: RG10 1456x1088, stride 2944, start-of-frame timestamp"]
    end
    DRV["nv_imx296.ko: this repo, GPL-2.0"]
    LIB["libimx296: Imx296Camera, USERPTR buffers, raw frames"]
    CPU["CPU consumer: word, or UnpackRaw10 and ToGray8"]
    GPU["jetson_imx296_gpu: CudaPinnedAllocator, shift in the first kernel"]
    SENSOR == "CSI-2 RAW10 plus 2 embedded lines" ==> NVCSI
    NVCSI ==> VI
    VI ==> NODE
    NODE == "frames" ==> LIB
    LIB ==> CPU
    LIB ==> GPU
    DRV -- "registers over I2C" --> SENSOR
    DRV -- "registers as a tegracam sensor" --> TCAM
    TCAM -- "DT mode properties: lanes, pix_clk_hz, format" --> VI
    LIB -. "controls: gain, exposure, frame_rate, group_hold" .-> NODE
    NODE -. "control setters" .-> TCAM
    TCAM -. "set_gain, set_exposure, set_frame_rate, set_group_hold" .-> DRV
```

## D3 Camera discovery

`FindCameras()` never trusts `/dev/videoN` or the I2C bus number: it reads the
node names from sysfs, follows the sensor's I2C bus to its device-tree node,
and takes the port from the mux channel in that path
([0010](adr/0010-find-cameras-by-name-and-mux-port.md)). The example values are
CAM0 on our system. Code:
[`src/jetson_imx296/imx296/discovery.cc`](../src/jetson_imx296/imx296/discovery.cc).

```mermaid
flowchart TD
    A["for each /sys/class/video4linux/*/name"] --> B{"name starts with nv_imx296 or vi-output, nv_imx296 ?"}
    B -- "no" --> SKIP["ignore"]
    B -- "v4l-subdevN" --> SUB["remember subdev by sensor name"]
    B -- "videoN with vi-output prefix" --> P["ParseSensorName: nv_imx296 10-001a gives bus 10, address 0x1a"]
    P --> OF["read link /sys/bus/i2c/devices/i2c-10/of_node"]
    OF --> PORT["PortFromOfNode: path ends in cam_i2cmux/i2c@0 gives port 0"]
    PORT --> CAM["CameraNodes: port 0 = CAM0 J20, video /dev/videoN, i2c bus and address"]
    SUB --> MATCH["attach /dev/v4l-subdevN whose name equals the sensor name"]
    CAM --> MATCH
    MATCH --> SORT["sort by port, unknown port -1 last"]
    SORT --> OPEN["FindCamera(port) and Imx296Camera::OpenPort(port)"]
```

## D4 Install, boot and DKMS lifecycle

`setup/install.sh` checks everything before it touches `/boot`, installs the
module with DKMS (or copies it with `--no-dkms`), and adds an `imx296` boot
entry beside the untouched `primary`
([0004](adr/0004-separate-imx296-boot-entry.md)). On each boot of that entry a
oneshot service fingerprints the kernel and NVIDIA's camera module and
rebuilds only when they changed
([0005](adr/0005-dkms-autoinstall-off-boot-rebuild.md)); the pre-build check
skips the build if `conftest.h` no longer matches
([0003](adr/0003-conftest-stand-in-checked-before-build.md)). Details:
[install.md](install.md),
[`setup/install.sh`](../setup/install.sh),
[`setup/nv_imx296-dkms-sync`](../setup/nv_imx296-dkms-sync).

```mermaid
flowchart TD
    I["sudo setup/install.sh, optionally --default or --no-dkms"] --> C{"checks: overlay built. DKMS: dkms installed and dkms-prebuild.sh passes, or with --no-dkms: module vermagic matches. One base DTB, LABEL primary present, overlay applies with fdtoverlay"}
    C -- "fail" --> X["exit, /boot untouched"]
    C -- "pass" --> N{"--no-dkms ?"}
    N -- "no" --> D["copy kernel/ to /usr/src/nv_imx296-1.0, dkms add, build with nv_imx296-dkms-sync --force, enable nv_imx296-dkms.service"]
    N -- "yes" --> K["copy kernel/nv_imx296.ko to /lib/modules/KVER/updates, depmod"]
    D -- "build failed" --> X
    D --> O["install .dtbo in /boot, back up extlinux.conf once, add LABEL imx296 after primary"]
    K --> O
    O --> DEF{"--default ?"}
    DEF -- "yes" --> DY["DEFAULT imx296"]
    DEF -- "no" --> DN["DEFAULT unchanged"]
    DY --> M["reboot: boot menu, 30 s timeout"]
    DN --> M
    M -- "primary kernel" --> P["stock device tree: no camera nodes, service skipped"]
    M -- "imx296" --> Q["FDT plus OVERLAYS: camera nodes, nv_imx296 loads"]
    Q --> S["nv_imx296-dkms.service: fingerprint of uname -r, DKMS version, tegra-camera.ko, Module.symvers, DKMS sources"]
    S --> T{"module installed and fingerprint unchanged ?"}
    T -- "yes" --> U["nothing to do"]
    T -- "no" --> V{"dkms-prebuild.sh"}
    V -- "exit 77" --> W["build skipped: cameras unavailable on this kernel"]
    V -- "pass" --> Y["dkms install, save fingerprint, modprobe nv_imx296"]
    R["sudo setup/install.sh --remove"] --> R2["strip LABEL imx296, DEFAULT primary, remove .dtbo, DKMS package, service, state and copied module, depmod"]
```

## D5 Control timing

`SetControls` with more than one field wraps the writes in the driver's group
hold, so the sensor latches exposure, gain and BLKLEVEL together; GAINDLY 0x09
delays the gain by a frame so it lands with the exposure
([0011](adr/0011-group-hold-and-gaindly-1-frame.md)). BLKLEVEL has no delay
and so takes effect one frame before the gain
([0012](adr/0012-black-level-servo-off.md)). The frame numbers are from
[`imx296_expgain`](learnings.md#exposure-gain-and-control-timing-imx296_expgain)
at 57 fps, with writes from frame n's callback (16.35-16.8 ms after frame n's
timestamp). A single `SetControl` takes the same path without the group hold:
the driver holds REGHOLD around its own writes.

```mermaid
sequenceDiagram
    participant App as Frame callback for frame n
    participant Lib as libimx296 SetControls
    participant Drv as tegracam and nv_imx296
    participant Sen as IMX296 sensor
    App->>Lib: SetControls with exposure and gain
    Lib->>Drv: group_hold = 1
    Drv->>Sen: CTRL08 REGHOLD = 1
    Lib->>Drv: frame_rate, if set
    Drv->>Sen: VMAX and SHS1
    Lib->>Drv: exposure
    Drv->>Sen: VMAX and SHS1
    Lib->>Drv: gain
    Drv->>Sen: GAIN and BLKLEVEL for that gain
    Lib->>Drv: group_hold = 0
    Drv->>Sen: CTRL08 REGHOLD = 0, all writes latch together
    Note over Sen: exposure and gain land on frame n+2 if written by about 16.37 ms after frame n, on n+3 from about 16.43 ms
    Note over Sen: BLKLEVEL lands one frame before the gain, so that one frame's black is off by the change in compensation
```

## D6 Phase-lock loop

Without trigger wiring the two cameras drift about 2.27 ppm apart.
`imx296_steer --lock` pairs their frames by timestamp and feeds the offsets to
`PhaseLockController`, which lengthens one frame of whichever camera is ahead
by whole lines ([0013](adr/0013-untriggered-cameras-software-phase-steering.md)).
It decides on the mean of 15 pairs with a 0.6-line deadband, because a
single-sample, half-line version limit-cycled in simulation, and then waits 6
pairs for the change to show up. Parameters are the `Config` defaults in
[`src/jetson_imx296/imx296/pair.h`](../src/jetson_imx296/imx296/pair.h); results in
[Two cameras](learnings.md#two-cameras-imx296_pair).

```mermaid
flowchart TD
    F0["CAM0 frame: counter_ns"] --> FP["FramePairer, tolerance half a frame period"]
    F1["CAM1 frame: counter_ns"] --> FP
    FP --> MP["matched pair: offset = CAM1 - CAM0"]
    MP --> H{"holdoff: still waiting after the last action? 6 pairs"}
    H -- "yes" --> DROP["skip this pair"]
    H -- "no" --> AVG{"15 pairs collected?"}
    AVG -- "no" --> NEXT["wait for the next pair"]
    AVG -- "yes" --> ERR["error in lines = (mean offset - target) / 14.815 us"]
    ERR --> DB{"abs error above 0.6 lines?"}
    DB -- "no" --> NONE["no action"]
    DB -- "yes" --> ACT["L = round of abs error, 1 to 1000 lines. Error above 0: lengthen CAM0. Below 0: lengthen CAM1"]
    ACT --> W1["that camera's next frame callback: frame_rate for VMAX 1125 + L"]
    W1 --> W2["the callback after: frame_rate back to VMAX 1125, 60 fps"]
    W2 --> EFF["one frame longer by L lines, seen in the 3rd frame after the writing callback"]
    EFF --> FP
```
