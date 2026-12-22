// SPDX-License-Identifier: MIT
/// @file sensor_i2c.h
/// @brief Direct sensor register access over /dev/i2c-N, for characterization
/// tools that change registers the driver has no control for (GAINDLY,
/// BLKLEVEL, ...) while streaming. I2C_SLAVE_FORCE because the driver owns
/// the address. The driver rewrites its registers at every stream start.

#ifndef JETSON_IMX296_TOOLS_SENSOR_I2C_H_
#define JETSON_IMX296_TOOLS_SENSOR_I2C_H_

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstdint>
#include <string>

namespace jetson_imx296::tools {

/// 7-bit I2C address of the IMX296 on both CSI ports.
inline constexpr int kSensorAddr = 0x1a;

/// Writes one byte to 16-bit register @p reg of the sensor on /dev/i2c-@p bus.
/// Opens and closes the device on every call. Returns false on any error.
inline bool I2cWrite(int bus, uint16_t reg, uint8_t val) {
  const std::string path = "/dev/i2c-" + std::to_string(bus);
  const int fd = open(path.c_str(), O_RDWR);
  if (fd < 0) return false;
  bool ok = ioctl(fd, I2C_SLAVE_FORCE, kSensorAddr) == 0;
  const uint8_t buf[3] = {uint8_t(reg >> 8), uint8_t(reg & 0xff), val};
  ok = ok && write(fd, buf, 3) == 3;
  close(fd);
  return ok;
}

/// Reads one byte of 16-bit register @p reg (address write, then a
/// separate read). Opens and closes the device on every call. Returns the
/// byte, or -1 on any error.
inline int I2cRead(int bus, uint16_t reg) {
  const std::string path = "/dev/i2c-" + std::to_string(bus);
  const int fd = open(path.c_str(), O_RDWR);
  if (fd < 0) return -1;
  uint8_t addr[2] = {uint8_t(reg >> 8), uint8_t(reg & 0xff)}, val = 0;
  const bool ok = ioctl(fd, I2C_SLAVE_FORCE, kSensorAddr) == 0 && write(fd, addr, 2) == 2 &&
                  read(fd, &val, 1) == 1;
  close(fd);
  return ok ? val : -1;
}

/// 16-bit little-endian register (low byte at @p reg), read as two single
/// bytes, so not atomic while the sensor updates it. Returns -1 on error.
inline int I2cRead16(int bus, uint16_t reg) {
  const int lo = I2cRead(bus, reg), hi = I2cRead(bus, uint16_t(reg + 1));
  return lo < 0 || hi < 0 ? -1 : lo | (hi << 8);
}
/// Writes a 16-bit little-endian register as two single-byte writes (low
/// byte first). Not atomic: while streaming, a frame can latch one byte
/// without the other; wrap multi-byte values in REGHOLD (0x3008 = 1, then
/// 0) to have them latched together. Returns false on any error.
inline bool I2cWrite16(int bus, uint16_t reg, uint16_t val) {
  return I2cWrite(bus, reg, uint8_t(val & 0xff)) && I2cWrite(bus, uint16_t(reg + 1), uint8_t(val >> 8));
}

}  // namespace jetson_imx296::tools

#endif  // JETSON_IMX296_TOOLS_SENSOR_I2C_H_
