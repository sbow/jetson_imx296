// SPDX-License-Identifier: MIT
#include "jetson_imx296/imx296/discovery.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace jetson_imx296::imx296 {
namespace fs = std::filesystem;
namespace {

constexpr const char kVideoPrefix[] = "vi-output, ";
constexpr const char kSensorPrefix[] = "nv_imx296 ";

std::string ReadLine(const fs::path& path) {
  std::ifstream in(path);
  std::string line;
  std::getline(in, line);
  return line;
}

}  // namespace

bool ParseSensorName(const std::string& name, int* bus, int* address) {
  std::string s = name;
  if (s.rfind(kVideoPrefix, 0) == 0) s = s.substr(sizeof kVideoPrefix - 1);
  if (s.rfind(kSensorPrefix, 0) != 0) return false;
  s = s.substr(sizeof kSensorPrefix - 1);
  int b = -1;
  unsigned a = 0;
  char tail = 0;
  if (std::sscanf(s.c_str(), "%d-%x%c", &b, &a, &tail) != 2 || b < 0) return false;
  *bus = b;
  *address = static_cast<int>(a);
  return true;
}

int PortFromOfNode(const std::string& of_node_path) {
  static const std::string kKey = "cam_i2cmux/i2c@";
  const size_t at = of_node_path.rfind(kKey);
  if (at == std::string::npos) return -1;
  const std::string rest = of_node_path.substr(at + kKey.size());
  if (rest.empty() || rest.find_first_not_of("0123456789") != std::string::npos)
    return -1;
  return std::stoi(rest);
}

std::vector<CameraNodes> FindCameras(const std::string& sysfs,
                                     const std::string& dev) {
  std::vector<CameraNodes> cams;
  std::error_code ec;
  const fs::path v4l = fs::path(sysfs) / "class/video4linux";
  std::vector<std::pair<std::string, std::string>> subdevs;  // sensor, node
  for (const auto& e : fs::directory_iterator(v4l, ec)) {
    const std::string node = e.path().filename().string();
    const std::string name = ReadLine(e.path() / "name");
    int bus, addr;
    if (!ParseSensorName(name, &bus, &addr)) continue;
    if (node.rfind("v4l-subdev", 0) == 0) {
      subdevs.emplace_back(name, node);
    } else if (node.rfind("video", 0) == 0 && name.rfind(kVideoPrefix, 0) == 0) {
      CameraNodes c;
      c.i2c_bus = bus;
      c.i2c_address = addr;
      c.sensor = name.substr(sizeof kVideoPrefix - 1);
      c.video = (fs::path(dev) / node).string();
      const fs::path of = fs::path(sysfs) / "bus/i2c/devices" /
                          ("i2c-" + std::to_string(bus)) / "of_node";
      const fs::path target = fs::read_symlink(of, ec);
      c.port = ec ? -1 : PortFromOfNode(target.generic_string());
      ec.clear();
      cams.push_back(c);
    }
  }
  for (auto& c : cams)
    for (const auto& [name, node] : subdevs)
      if (name == c.sensor) c.subdev = (fs::path(dev) / node).string();
  std::sort(cams.begin(), cams.end(), [](const CameraNodes& a, const CameraNodes& b) {
    const unsigned pa = static_cast<unsigned>(a.port), pb = static_cast<unsigned>(b.port);
    return pa != pb ? pa < pb : a.i2c_bus < b.i2c_bus;  // -1 sorts last.
  });
  return cams;
}

std::optional<CameraNodes> FindCamera(int port, const std::string& sysfs,
                                      const std::string& dev) {
  for (const auto& c : FindCameras(sysfs, dev))
    if (c.port == port) return c;
  return std::nullopt;
}

const char* PortName(int port) {
  switch (port) {
    case 0: return "CAM0";
    case 1: return "CAM1";
    default: return "CAM?";
  }
}

}  // namespace jetson_imx296::imx296
