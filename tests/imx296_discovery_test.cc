// SPDX-License-Identifier: MIT
// Unit tests for imx296/discovery.h against a fake sysfs tree shaped like
// the one on the dev kit (names and links copied from a real boot), with a
// RealSense taking the low video numbers.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

#include "jetson_imx296/imx296/discovery.h"

namespace fs = std::filesystem;
namespace im = jetson_imx296::imx296;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

void Node(const fs::path& sys, const std::string& node, const std::string& name) {
  fs::create_directories(sys / "class/video4linux" / node);
  std::ofstream(sys / "class/video4linux" / node / "name") << name << "\n";
}

void Bus(const fs::path& sys, int bus, const std::string& of_target) {
  const fs::path d = sys / "bus/i2c/devices" / ("i2c-" + std::to_string(bus));
  fs::create_directories(d);
  fs::create_symlink(of_target, d / "of_node");
}

}  // namespace

int main() {
  int bus = 0, addr = 0;
  Check(im::ParseSensorName("vi-output, nv_imx296 10-001a", &bus, &addr) &&
            bus == 10 && addr == 0x1a,
        "parse video node name");
  Check(im::ParseSensorName("nv_imx296 9-001a", &bus, &addr) && bus == 9,
        "parse subdev name");
  Check(!im::ParseSensorName("vi-output, nv_imx219 9-0010", &bus, &addr),
        "reject other sensors");
  Check(!im::ParseSensorName("Intel(R) RealSense(TM) Depth Ca", &bus, &addr),
        "reject USB cameras");
  Check(!im::ParseSensorName("nv_imx296 10-001a junk", &bus, &addr),
        "reject trailing text");
  Check(im::PortFromOfNode("../../../../firmware/devicetree/base/bus@0/"
                           "cam_i2cmux/i2c@1") == 1,
        "port from of_node link");
  Check(im::PortFromOfNode("/firmware/devicetree/base/bus@0/i2c@3180000") == -1,
        "non-mux bus has no port");

  const fs::path root = fs::temp_directory_path() /
                        ("imx296_discovery_test_" + std::to_string(::getpid()));
  const fs::path sys = root / "sys";
  // As seen on 2026-12-20: CAM0 on video2, CAM1 on video5, D455 elsewhere.
  Node(sys, "video0", "Intel(R) RealSense(TM) Depth Ca");
  Node(sys, "video2", "vi-output, nv_imx296 10-001a");
  Node(sys, "video5", "vi-output, nv_imx296 9-001a");
  Node(sys, "v4l-subdev0", "nv_imx296 9-001a");
  Node(sys, "v4l-subdev1", "nv_imx296 10-001a");
  Node(sys, "v4l-subdev2", "13e00000.host1x:nvcsi@15a00000--2");
  Bus(sys, 9, "../../../../firmware/devicetree/base/bus@0/cam_i2cmux/i2c@1");
  Bus(sys, 10, "../../../../firmware/devicetree/base/bus@0/cam_i2cmux/i2c@0");

  const auto cams = im::FindCameras(sys.string(), "/dev");
  Check(cams.size() == 2, "finds two cameras, ignores the RealSense");
  if (cams.size() == 2) {
    Check(cams[0].port == 0 && cams[0].i2c_bus == 10 &&
              cams[0].video == "/dev/video2" &&
              cams[0].subdev == "/dev/v4l-subdev1",
          "CAM0 = bus 10, video2, subdev1 (sorted by port)");
    Check(cams[1].port == 1 && cams[1].i2c_bus == 9 &&
              cams[1].video == "/dev/video5" &&
              cams[1].subdev == "/dev/v4l-subdev0",
          "CAM1 = bus 9, video5, subdev0");
    Check(cams[0].sensor == "nv_imx296 10-001a" && cams[0].i2c_address == 0x1a,
          "sensor name and address");
  }
  const auto cam1 = im::FindCamera(1, sys.string(), "/dev");
  Check(cam1 && cam1->video == "/dev/video5", "FindCamera(1)");
  Check(!im::FindCamera(2, sys.string(), "/dev"), "FindCamera(2) is empty");
  Check(im::FindCameras((root / "nothing").string()).empty(),
        "missing sysfs gives no cameras, no exception");

  fs::remove_all(root);
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
