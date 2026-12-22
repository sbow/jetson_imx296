// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file load_generator.h
/// @brief Synthetic host load for latency-under-load measurements.
///
/// Spec syntax (comma separated, any order):
///   cpu=N   N threads spinning on arithmetic (N = "all" for every CPU)
///   mem=N   N threads copying between two 64 MiB buffers (memory bandwidth
///           and last-level cache pressure; on the Jetson the GPU shares this
///           memory)
/// e.g. "cpu=all", "cpu=8,mem=4". Load threads run under SCHED_OTHER at
/// nice 0, like ordinary application threads, even if started from a
/// SCHED_FIFO thread.

#ifndef JETSON_IMX296_TOOLS_LOAD_GENERATOR_H_
#define JETSON_IMX296_TOOLS_LOAD_GENERATOR_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace jetson_imx296::tools {

struct LoadSpec {
  int cpu_threads = 0;
  int mem_threads = 0;

  bool empty() const { return cpu_threads == 0 && mem_threads == 0; }
  /// Canonical text, e.g. "cpu=20,mem=4", or "none".
  std::string ToString() const;
  /// Parses @p text (see file comment). Returns false and fills @p error on a
  /// malformed spec.
  static bool Parse(const std::string& text, LoadSpec* spec,
                    std::string* error);
};

/// Runs the load in @p spec until Stop() or destruction.
class LoadGenerator {
 public:
  LoadGenerator() = default;
  ~LoadGenerator() { Stop(); }
  LoadGenerator(const LoadGenerator&) = delete;
  LoadGenerator& operator=(const LoadGenerator&) = delete;

  /// Starts the threads (and allocates and touches the copy buffers before
  /// returning, so the load is at full strength immediately).
  void Start(const LoadSpec& spec);
  void Stop();

  /// Work done so far: arithmetic loop iterations (x 2^20) and bytes copied.
  uint64_t cpu_mega_iterations() const { return cpu_iterations_ >> 20; }
  uint64_t bytes_copied() const { return bytes_copied_; }

 private:
  std::atomic<bool> stop_{false};
  std::atomic<uint64_t> cpu_iterations_{0};
  std::atomic<uint64_t> bytes_copied_{0};
  std::vector<std::thread> threads_;
};

}  // namespace jetson_imx296::tools

#endif  // JETSON_IMX296_TOOLS_LOAD_GENERATOR_H_
