// SPDX-License-Identifier: MIT
// Unit tests for imx296/pixel.h on synthetic frames laid out as VI writes
// them (MSB-aligned RAW10 with replicated low bits, padded stride).

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "jetson_imx296/imx296/pixel.h"

namespace px = jetson_imx296::imx296;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

}  // namespace

int main() {
  // Word layout, including the values measured on hardware.
  Check(px::WordFromRaw10(0) == 0 && px::WordFromRaw10(1023) == 65535,
        "word layout spans 0..65535");
  Check(px::WordFromRaw10(63) == 4035 && px::WordFromRaw10(62) == 3971,
        "word layout matches captured black-level words (4035, 3971)");
  bool round = true;
  for (int v = 0; v <= 1023; ++v) round &= px::Raw10(px::WordFromRaw10(v)) == v;
  Check(round, "Raw10(WordFromRaw10(v)) == v for all 1024 values");

  // A padded frame: 1456 pixels, stride 2944 bytes, padding poisoned.
  const int w = 1456, h = 16, stride = 2944;
  std::vector<uint16_t> frame(stride / 2 * h, 0xffff);
  std::vector<uint16_t> truth(size_t(w) * h);
  std::mt19937 rng(1);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const uint16_t v = rng() % 1024;
      truth[size_t(y) * w + x] = v;
      frame[size_t(y) * (stride / 2) + x] = px::WordFromRaw10(v);
    }

  std::vector<uint16_t> out(size_t(w) * h, 0xbeef);
  px::UnpackRaw10(frame.data(), w, h, stride, out.data(), w);
  Check(out == truth, "UnpackRaw10 compacts a padded frame to 0..1023");

  std::vector<uint8_t> g8(size_t(w) * h);
  px::ToGray8(frame.data(), w, h, stride, g8.data(), w);
  bool g8ok = true;
  for (size_t i = 0; i < g8.size(); ++i) g8ok &= g8[i] == truth[i] >> 2;
  Check(g8ok, "ToGray8 gives the top 8 of the 10 bits");

  Check(px::CountLayoutViolations(frame.data(), w, h, stride) == 0,
        "a correct frame has no layout violations (padding not checked)");
  frame[5] ^= 1;                                // corrupt a low bit
  frame[stride / 2 * 3 + w - 1] = 0x8000;       // and the last pixel of a row
  Check(px::CountLayoutViolations(frame.data(), w, h, stride) == 2,
        "corrupted words are counted");
  // The failure seen with an unaligned stride: last 16 pixels of a row = 0.
  // Zero is a valid word, so this needs a content check, not the layout check.
  Check(px::WordFromRaw10(0) == 0, "zeroed pixels are valid words (documented "
                                   "limit of CountLayoutViolations)");

  // PGM output.
  const std::string path = "imx296_pixel_test.pgm";
  Check(px::WritePgm(path.c_str(), g8.data(), w, h, w, 255), "WritePgm 8-bit");
  std::ifstream in(path, std::ios::binary);
  std::string header;
  std::getline(in, header);
  Check(header == "P5", "PGM magic");
  in.close();
  std::remove(path.c_str());
  Check(px::WritePgm(path.c_str(), out.data(), w, h, w * 2, 1023),
        "WritePgm 16-bit");
  std::remove(path.c_str());

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
