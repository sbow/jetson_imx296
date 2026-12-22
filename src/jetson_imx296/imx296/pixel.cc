// SPDX-License-Identifier: MIT
#include "jetson_imx296/imx296/pixel.h"

#include <cstdio>
#include <vector>

namespace jetson_imx296::imx296 {
namespace {

const uint16_t* Row(const void* base, size_t stride, int y) {
  return reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(base) +
                                           stride * static_cast<size_t>(y));
}

}  // namespace

void UnpackRaw10(const void* src, int width, int height, size_t src_stride_bytes,
                 uint16_t* dst, size_t dst_stride_px) {
  for (int y = 0; y < height; ++y) {
    const uint16_t* s = Row(src, src_stride_bytes, y);
    uint16_t* d = dst + dst_stride_px * static_cast<size_t>(y);
    for (int x = 0; x < width; ++x) d[x] = Raw10(s[x]);
  }
}

void ToGray8(const void* src, int width, int height, size_t src_stride_bytes,
             uint8_t* dst, size_t dst_stride) {
  for (int y = 0; y < height; ++y) {
    const uint16_t* s = Row(src, src_stride_bytes, y);
    uint8_t* d = dst + dst_stride * static_cast<size_t>(y);
    for (int x = 0; x < width; ++x) d[x] = static_cast<uint8_t>(s[x] >> 8);
  }
}

size_t CountLayoutViolations(const void* src, int width, int height,
                             size_t src_stride_bytes) {
  size_t bad = 0;
  for (int y = 0; y < height; ++y) {
    const uint16_t* s = Row(src, src_stride_bytes, y);
    for (int x = 0; x < width; ++x) bad += WordFromRaw10(Raw10(s[x])) != s[x];
  }
  return bad;
}

bool WritePgm(const char* path, const void* data, int width, int height,
              size_t stride_bytes, int maxval) {
  FILE* f = std::fopen(path, "wb");
  if (f == nullptr) return false;
  std::fprintf(f, "P5\n%d %d\n%d\n", width, height, maxval);
  bool ok = true;
  if (maxval < 256) {
    for (int y = 0; y < height && ok; ++y)
      ok = std::fwrite(static_cast<const uint8_t*>(data) + stride_bytes * y, 1,
                       width, f) == static_cast<size_t>(width);
  } else {
    std::vector<uint8_t> row(static_cast<size_t>(width) * 2);
    for (int y = 0; y < height && ok; ++y) {
      const uint16_t* s = Row(data, stride_bytes, y);
      for (int x = 0; x < width; ++x) {
        row[2 * x] = static_cast<uint8_t>(s[x] >> 8);
        row[2 * x + 1] = static_cast<uint8_t>(s[x] & 0xff);
      }
      ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
  }
  return std::fclose(f) == 0 && ok;
}

}  // namespace jetson_imx296::imx296
