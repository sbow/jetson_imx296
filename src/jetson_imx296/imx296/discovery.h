// SPDX-License-Identifier: MIT
/// @file discovery.h
/// @brief Finds the IMX296 cameras by name in sysfs.
///
/// `/dev/videoN` numbers change between boots (USB cameras can take numbers
/// before or after them), so cameras are found by their V4L2 names:
///
///     /sys/class/video4linux/videoN/name      "vi-output, nv_imx296 10-001a"
///     /sys/class/video4linux/v4l-subdevN/name "nv_imx296 10-001a"
///
/// `10-001a` is I2C bus 10, address 0x1a. The bus is a channel of the camera
/// I2C mux; its device-tree node (`/sys/bus/i2c/devices/i2c-10/of_node` ->
/// `.../cam_i2cmux/i2c@0`) gives the connector: channel 0 = CAM0 (J20),
/// channel 1 = CAM1 (J21). Bus numbers are assigned at boot too, so the port
/// is always derived, never assumed.
///
/// CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_IMX296_DISCOVERY_H_
#define JETSON_IMX296_IMX296_DISCOVERY_H_

#include <optional>
#include <string>
#include <vector>

namespace jetson_imx296::imx296 {

/// One camera's nodes.
struct CameraNodes {
  int port = -1;        ///< 0 = CAM0 (J20), 1 = CAM1 (J21); -1 if unknown.
  int i2c_bus = -1;     ///< e.g. 10.
  int i2c_address = 0;  ///< 0x1a.
  std::string sensor;   ///< Driver's name for the sensor, e.g. "nv_imx296 10-001a".
  std::string video;    ///< e.g. "/dev/video2".
  std::string subdev;   ///< e.g. "/dev/v4l-subdev1"; empty if not found.
};

/// Parses "nv_imx296 10-001a" (or with a "vi-output, " prefix) into bus and
/// address. Returns false if @p name is not an nv_imx296 sensor.
bool ParseSensorName(const std::string& name, int* bus, int* address);

/// Parses a device-tree path ending in "cam_i2cmux/i2c@N" and returns N, or
/// -1 if the path is not a camera mux channel.
int PortFromOfNode(const std::string& of_node_path);

/// All IMX296 cameras, sorted by port (unknown ports last). @p sysfs is the
/// sysfs mount point and @p dev the device directory; tests pass a fake tree.
std::vector<CameraNodes> FindCameras(const std::string& sysfs = "/sys",
                                     const std::string& dev = "/dev");

/// The camera on @p port, if present.
std::optional<CameraNodes> FindCamera(int port,
                                      const std::string& sysfs = "/sys",
                                      const std::string& dev = "/dev");

/// "CAM0", "CAM1" or "CAM?".
const char* PortName(int port);

}  // namespace jetson_imx296::imx296

#endif  // JETSON_IMX296_IMX296_DISCOVERY_H_
