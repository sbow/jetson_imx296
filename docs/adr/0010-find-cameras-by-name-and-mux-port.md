# 0010. Find cameras by name and mux port, never by /dev/videoN

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

`/dev/videoN` numbers are not stable: on one boot the IMX296 nodes were
video0/video1 and a RealSense D455 took video2-7; on the next, CAM0 was
video2 and CAM1 video5; a module reload moved CAM0 from video2 to video5. I2C
bus numbers of the mux channels are also assigned at boot (observed: bus 10
for CAM0, bus 9 for CAM1). The video and subdev nodes carry the sensor's
name, e.g. `vi-output, nv_imx296 10-001a`.

## Decision

`FindCameras()` (`src/jetson_imx296/imx296/discovery.cc`):

1. reads `/sys/class/video4linux/*/name` and keeps `video*` nodes named
   `vi-output, nv_imx296 <bus>-<addr>`;
2. resolves `/sys/bus/i2c/devices/i2c-<bus>/of_node` and takes the port from
   the path's `cam_i2cmux/i2c@N` (channel 0 = CAM0 / J20, 1 = CAM1 / J21);
3. matches the `v4l-subdev*` node with the same sensor name;
4. sorts by port (unknown last).

`Imx296Camera::OpenPort(port)` uses it; all tools address cameras by port.
Sysfs and `/dev` roots are parameters so the unit test runs on a fake tree.

## Consequences

- Tools keep working across boots, reloads and other V4L2 devices.
- The port depends on the overlay's node names (`cam_i2cmux/i2c@N`) and the
  driver name `nv_imx296`; another overlay or driver name gives port -1.
- Programs elsewhere that open a camera by a fixed number (e.g. RealSense
  code) can break while the `imx296` entry is booted.

## Evidence

- Commits `915677c` (finding), `198fa5c` (discovery).
- [Learnings: Bring-up on hardware](../learnings.md#bring-up-on-hardware-driver--overlay).
- [`src/jetson_imx296/imx296/discovery.h`](../../src/jetson_imx296/imx296/discovery.h),
  [`tests/imx296_discovery_test.cc`](../../tests/imx296_discovery_test.cc),
  [install.md, step 4](../install.md#4-verify-after-booting-the-imx296-entry).
- Diagram: [architecture.md, D3](../architecture.md#d3-camera-discovery).
