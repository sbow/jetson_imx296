// SPDX-License-Identifier: MIT
// Minimal libimx296 example: open one camera, stream for a second, keep the
// last frame as plain 10-bit values and save it as a 16-bit PGM.
//
//   capture_one [port] [exposure_us] [out.pgm]    defaults: 0 5000 frame.pgm
//
// Built in-tree (build/capture_one) and as a standalone project against the
// installed package (examples/CMakeLists.txt). Needs the driver loaded.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pixel.h"

namespace im = jetson_imx296::imx296;

int main(int argc, char** argv) {
  const int port = argc > 1 ? std::atoi(argv[1]) : 0;
  const int64_t exposure_us = argc > 2 ? std::atoll(argv[2]) : 5000;
  const char* out = argc > 3 ? argv[3] : "frame.pgm";

  std::string err;
  auto cam = im::Imx296Camera::OpenPort(port, &err);  // found by port, not /dev/videoN
  if (!cam) {
    std::fprintf(stderr, "open CAM%d: %s\n", port, err.c_str());
    return 1;
  }

  // Frame::data is only valid inside on_frame, which runs on the capture
  // thread: copy (here, unpack to 10-bit values) what must outlive it.
  std::mutex mu;
  std::vector<uint16_t> image(size_t(im::kWidth) * im::kHeight);
  std::atomic<int> frames{0};

  im::StreamConfig cfg;
  cfg.controls.exposure_us = exposure_us;
  cfg.controls.gain = 0;  // 0.1 dB units
  cfg.on_frame = [&](const im::Frame& f) {
    std::lock_guard<std::mutex> lock(mu);
    im::UnpackRaw10(f.data, f.width, f.height, f.stride_bytes, image.data(),
                    size_t(f.width));
    ++frames;
  };
  cfg.on_event = [](const std::string& e) { std::fprintf(stderr, "event: %s\n", e.c_str()); };

  auto started = cam->StartStreaming(cfg);
  if (!started.ok) {
    std::fprintf(stderr, "start: %s\n", started.error.c_str());
    return 1;
  }
  std::this_thread::sleep_for(std::chrono::seconds(1));
  cam->StopStreaming();

  const auto& s = cam->stats();
  std::printf("CAM%d: %d frames, dropped %llu, missed %llu\n", port, frames.load(),
              (unsigned long long)s.dropped.load(), (unsigned long long)s.missed.load());
  if (frames == 0) return 1;

  std::lock_guard<std::mutex> lock(mu);
  if (!im::WritePgm(out, image.data(), im::kWidth, im::kHeight,
                    size_t(im::kWidth) * sizeof(uint16_t), 1023)) {
    std::fprintf(stderr, "cannot write %s\n", out);
    return 1;
  }
  std::printf("wrote %s (16-bit PGM, maxval 1023)\n", out);
  return 0;
}
