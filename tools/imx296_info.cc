// SPDX-License-Identifier: MIT
/// @file imx296_info.cc
/// @brief Lists the IMX296 cameras: port, nodes, capture format and every
/// control with its range and current value. No root needed.
///
/// usage: imx296_info [--port 0|1]

#include <cstdio>
#include <cstdlib>
#include <string>

#include "jetson_imx296/imx296/camera.h"

namespace im = jetson_imx296::imx296;

int main(int argc, char** argv) {
  int only_port = -1;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) {
      only_port = std::atoi(argv[++i]);
    } else {
      std::fprintf(stderr, "usage: %s [--port 0|1]\n", argv[0]);
      return 2;
    }
  }
  const auto cams = im::FindCameras();
  if (cams.empty()) {
    std::printf("no IMX296 cameras found (boot the imx296 entry; see "
                "docs/install.md)\n");
    return 1;
  }
  int rc = 0;
  for (const auto& n : cams) {
    if (only_port >= 0 && n.port != only_port) continue;
    std::printf("%s  %s  i2c-%d 0x%02x  %s  %s\n", im::PortName(n.port),
                n.sensor.c_str(), n.i2c_bus, n.i2c_address, n.video.c_str(),
                n.subdev.empty() ? "(no subdev)" : n.subdev.c_str());
    std::string err;
    auto cam = im::Imx296Camera::Open(n, &err);
    if (!cam) {
      std::printf("  open failed: %s\n", err.c_str());
      rc = 1;
      continue;
    }
    const auto& f = cam->format();
    std::printf("  format %dx%d RG10 (mono data), stride %u bytes, %u bytes/frame\n",
                f.width, f.height, f.stride_bytes, f.size_bytes);
    std::printf("  %-28s %12s %12s %12s %12s\n", "control", "value", "min",
                "max", "default");
    for (const auto& c : cam->ListControls()) {
      const auto v = cam->GetControl(c.name);
      std::printf("  %-28s %12s %12lld %12lld %12lld%s\n", c.name.c_str(),
                  v.ok ? std::to_string(v.value).c_str() : "-",
                  (long long)c.minimum, (long long)c.maximum,
                  (long long)c.default_value, c.read_only ? "  (read-only)" : "");
    }
  }
  return rc;
}
