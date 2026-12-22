// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file imx296_load.cc
/// @brief Standalone host load, for running beside any measurement tool
/// (load from another process, as on a robot running several programs).
///
/// Usage: build/imx296_load LOAD [--seconds N]
///   LOAD: cpu=N, mem=N, comma separated; N may be "all" (see
///         tools/load_generator.h). Runs until Ctrl-C or --seconds.

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "load_generator.h"

namespace {
std::atomic<bool> g_stop{false};
}

int main(int argc, char** argv) {
  std::string spec_text;
  double seconds = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--seconds" && i + 1 < argc) {
      seconds = std::atof(argv[++i]);
    } else if (spec_text.empty() && a[0] != '-') {
      spec_text = a;
    } else {
      spec_text.clear();
      break;
    }
  }
  jetson_imx296::tools::LoadSpec spec;
  std::string error;
  if (spec_text.empty() ||
      !jetson_imx296::tools::LoadSpec::Parse(spec_text, &spec, &error) ||
      spec.empty()) {
    std::fprintf(stderr, "usage: %s cpu=N[,mem=N] [--seconds N]%s%s\n",
                 argv[0], error.empty() ? "" : "\nerror: ", error.c_str());
    return 2;
  }
  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
  jetson_imx296::tools::LoadGenerator load;
  load.Start(spec);
  std::printf("load %s running%s\n", spec.ToString().c_str(),
              seconds > 0 ? "" : " (Ctrl-C to stop)");
  const auto start = std::chrono::steady_clock::now();
  while (!g_stop) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (seconds > 0 && std::chrono::duration<double>(
                           std::chrono::steady_clock::now() - start)
                               .count() >= seconds)
      break;
  }
  load.Stop();
  const double s = std::chrono::duration<double>(
                       std::chrono::steady_clock::now() - start)
                       .count();
  std::printf("ran %.1f s: %.0f M iterations/s, %.2f GB/s copied\n", s,
              load.cpu_mega_iterations() / s, load.bytes_copied() / s / 1e9);
  return 0;
}
