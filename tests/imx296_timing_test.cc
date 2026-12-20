// Unit test for kernel/imx296_timing.h, the arithmetic shared by the kernel
// driver and userspace. Expected values are worked by hand from the
// constants in the header (mainline imx296.c), not taken from the code.
#include "imx296_timing.h"

#include <cstdio>
#include <cstdint>

namespace {
int failures = 0;

void Check(bool ok, const char* what, long long got, long long want) {
  if (!ok) {
    std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
    ++failures;
  } else {
    std::printf("ok   %s = %lld\n", what, got);
  }
}
#define EQ(expr, want) Check((expr) == (want), #expr, (long long)(expr), (long long)(want))
}  // namespace

int main() {
  const uint32_t hmax = IMX296_HMAX_DEFAULT;  // 1100

  // 1100 / 74.25 MHz = 14.8148148 us.
  EQ(imx296_line_ps(hmax), 14814815ull);

  // 60 fps: 74.25e6 / (60 * 1100) = 1125 lines exactly; 16.6667 ms.
  EQ(imx296_vmax_for_ufps(60000000ull, hmax, IMX296_HEIGHT), 1125u);
  EQ(imx296_frame_ps(1125, hmax), 16666666667ull);
  EQ(imx296_ufps(1125, hmax), 60000000ull);

  // Fastest full-frame rate: VMAX = 1088 + 30 = 1118 -> 60.3757 fps.
  EQ(imx296_vmax_min(IMX296_HEIGHT), 1118u);
  EQ(imx296_vmax_for_ufps(1000000000ull, hmax, IMX296_HEIGHT), 1118u);
  EQ(imx296_ufps(1118, hmax), 60375671ull);

  // 1 fps: 67500 lines. 0 fps (invalid) -> the slowest the register allows.
  EQ(imx296_vmax_for_ufps(1000000ull, hmax, IMX296_HEIGHT), 67500u);
  EQ(imx296_vmax_for_ufps(0, hmax, IMX296_HEIGHT), IMX296_VMAX_MAX);

  // 10 ms exposure: (10000 - 14.26) us / 14.8148 us = 674.03 -> 674 lines,
  // SHS1 = 1125 - 674 = 451, effective 674 * 14.814815 + 14.26 = 9999.445 us.
  EQ(imx296_exposure_lines(10000, 1125, hmax), 674u);
  EQ(imx296_shs1(674, 1125), 451u);
  EQ(imx296_exposure_ns(674, hmax), 9999445ull);

  // Clamps: shorter than the offset -> 1 line; longer than the frame -> VMAX.
  EQ(imx296_exposure_lines(1, 1125, hmax), 1u);
  EQ(imx296_exposure_lines(1000000, 1125, hmax), 1125u);
  EQ(imx296_shs1(1125, 1125), 0u);

  // Gain: 0.1 dB codes, 0..480.
  EQ(imx296_gain_code(-5), 0u);
  EQ(imx296_gain_code(123), 123u);
  EQ(imx296_gain_code(1000), 480u);

  // Temperature: 246.312 - 0.304 * 700 = 33.512 C; only 10 bits are used.
  EQ(imx296_temp_mc(700), 33512);
  EQ(imx296_temp_mc(700 | 0xfc00), 33512);

  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
