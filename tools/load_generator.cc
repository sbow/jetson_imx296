// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
#include "load_generator.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>

#include "jetson_imx296/core/realtime.h"

namespace jetson_imx296::tools {
namespace {

constexpr size_t kCopyBytes = 64u << 20;

void BecomeOrdinary() {
  // Threads inherit SCHED_FIFO from their creator; a load thread must not.
  jetson_imx296::ApplyToCurrentThread({.fifo_priority = -1}, nullptr);
}

}  // namespace

std::string LoadSpec::ToString() const {
  if (empty()) return "none";
  std::string out;
  if (cpu_threads) out += "cpu=" + std::to_string(cpu_threads);
  if (mem_threads)
    out += (out.empty() ? "" : ",") + std::string("mem=") +
           std::to_string(mem_threads);
  return out;
}

bool LoadSpec::Parse(const std::string& text, LoadSpec* spec,
                     std::string* error) {
  LoadSpec out;
  std::stringstream ss(text);
  std::string item;
  while (std::getline(ss, item, ',')) {
    if (item.empty() || item == "none") continue;
    const size_t eq = item.find('=');
    const std::string key = item.substr(0, eq);
    const std::string value = eq == std::string::npos ? "" : item.substr(eq + 1);
    int n = 0;
    if (value == "all") {
      n = static_cast<int>(std::thread::hardware_concurrency());
    } else {
      char* end = nullptr;
      n = static_cast<int>(std::strtol(value.c_str(), &end, 10));
      if (value.empty() || *end != '\0' || n < 0 || n > 1024) {
        *error = "bad thread count in \"" + item + "\"";
        return false;
      }
    }
    if (key == "cpu") {
      out.cpu_threads = n;
    } else if (key == "mem") {
      out.mem_threads = n;
    } else {
      *error = "unknown load \"" + key + "\" (want cpu=N or mem=N)";
      return false;
    }
  }
  *spec = out;
  return true;
}

void LoadGenerator::Start(const LoadSpec& spec) {
  Stop();
  stop_ = false;
  for (int i = 0; i < spec.cpu_threads; ++i)
    threads_.emplace_back([this, i] {
      BecomeOrdinary();
      // Dependent integer and FP chains: keeps the core busy without memory.
      uint64_t x = 0x9e3779b97f4a7c15ull + i;
      double y = 1.0 + i;
      uint64_t local = 0;
      while (!stop_.load(std::memory_order_relaxed)) {
        for (int k = 0; k < 4096; ++k) {
          x ^= x << 13;
          x ^= x >> 7;
          x ^= x << 17;
          y = y * 1.0000001 + 1e-9;
        }
        local += 4096;
        if ((local & 0xfffff) == 0) cpu_iterations_ += 0x100000;
      }
      volatile double sink = y + double(x);
      (void)sink;
    });
  std::atomic<int> ready{0};
  for (int i = 0; i < spec.mem_threads; ++i)
    threads_.emplace_back([this, &ready] {
      BecomeOrdinary();
      std::unique_ptr<char[]> a(new char[kCopyBytes]);
      std::unique_ptr<char[]> b(new char[kCopyBytes]);
      std::memset(a.get(), 1, kCopyBytes);
      std::memset(b.get(), 2, kCopyBytes);
      ++ready;
      bool flip = false;
      while (!stop_.load(std::memory_order_relaxed)) {
        // 1 MiB chunks so Stop() is prompt.
        for (size_t off = 0; off < kCopyBytes && !stop_; off += 1u << 20)
          std::memcpy((flip ? a : b).get() + off, (flip ? b : a).get() + off,
                      1u << 20);
        bytes_copied_ += kCopyBytes;
        flip = !flip;
      }
    });
  while (ready < spec.mem_threads) std::this_thread::yield();
}

void LoadGenerator::Stop() {
  stop_ = true;
  for (auto& t : threads_) t.join();
  threads_.clear();
}

}  // namespace jetson_imx296::tools
