// SPDX-License-Identifier: MIT
/// @file imx296_stream.cc
/// @brief Streams one or both IMX296 cameras and reports frame rate, period
/// jitter, drops, VI errors and dequeue latency; optionally saves frames,
/// runs a GPU consumer, adds host load and writes a TOML report.
///
/// usage: imx296_stream [--port 0|1] [--seconds S] [--fps F] [--exposure US]
///                      [--gain DB10] [--save DIR] [--cuda] [--mmap] [--rt PRIO]
///                      [--cpu N] [--load SPEC] [--report FILE]
///
/// Default: every camera found, 10 s at the driver defaults (60 fps, 10 ms,
/// gain 0).
///  --save DIR   writes each camera's 10th frame as DIR/camN.pgm (8-bit) and
///               DIR/camN_raw10.pgm (16-bit PGM, maxval 1023).
///  --cuda       frames land in CUDA mapped pinned memory (V4L2 USERPTR) and
///               a GPU kernel reads every frame in place, applying the 10-bit
///               shift itself (cuda/frame_stats.h). Reports kernel time.
///  --mmap       VI's own (uncached) buffers instead of host memory; for
///               comparison only.
///  --rt PRIO    capture threads SCHED_FIFO PRIO (needs rtprio or root);
///               --cpu N pins them to CPU N.
///  --load SPEC  background load, as imx296_load (e.g. "cpu=6,mem=2").
///
/// "latency" is dequeue time minus the frame timestamp (start of frame,
/// converted to CLOCK_MONOTONIC), so it includes one readout (~16.1 ms).
/// "missed" counts frames VI skipped without a sequence gap (see camera.h).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/core/realtime.h"
#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pixel.h"
#include "load_generator.h"
#ifdef JETSON_IMX296_HAVE_CUDA
#include "jetson_imx296/gpu/frame_stats.h"
#include "jetson_imx296/gpu/pinned_allocator.h"
#endif

namespace im = jetson_imx296::imx296;
using jetson_imx296::HostClock;

namespace {

struct Summary {
  double mean = 0, sd = 0, min = 0, p50 = 0, p99 = 0, max = 0;
};

Summary Summarize(std::vector<double> v) {
  Summary s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  double sum = 0, sq = 0;
  for (double x : v) sum += x;
  s.mean = sum / v.size();
  for (double x : v) sq += (x - s.mean) * (x - s.mean);
  s.sd = std::sqrt(sq / v.size());
  s.min = v.front();
  s.max = v.back();
  s.p50 = v[v.size() / 2];
  s.p99 = v[std::min(v.size() - 1, size_t(v.size() * 0.99))];
  return s;
}

struct PerCamera {
  std::unique_ptr<im::Imx296Camera> cam;
  std::mutex mu;
  std::vector<int64_t> stamp_ns;
  std::vector<double> latency_us;
  std::vector<double> gpu_ms;
  uint64_t gpu_errors = 0;
  double last_mean = 0;
  bool saved = false;
};

int64_t Ns(HostClock::time_point t) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             t.time_since_epoch()).count();
}

void Usage(const char* argv0) {
  std::fprintf(stderr,
               "usage: %s [--port 0|1] [--seconds S] [--fps F] [--exposure US] "
               "[--gain DB10]\n          [--save DIR] [--cuda] [--mmap] [--rt PRIO] "
               "[--cpu N] [--load SPEC] [--report FILE]\n",
               argv0);
}

}  // namespace

int main(int argc, char** argv) {
  int only_port = -1;
  double seconds = 10;
  im::Controls controls;
  std::string save_dir, report_path, load_text;
  bool use_cuda = false, use_mmap = false;
  jetson_imx296::ThreadSchedule sched;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--cuda") use_cuda = true;
    else if (a == "--mmap") use_mmap = true;
    else if ((a == "--port") && (v = next())) only_port = std::atoi(v);
    else if (a == "--seconds" && (v = next())) seconds = std::atof(v);
    else if (a == "--fps" && (v = next())) controls.frame_rate = std::atof(v);
    else if (a == "--exposure" && (v = next())) controls.exposure_us = std::atoll(v);
    else if (a == "--gain" && (v = next())) controls.gain = std::atoll(v);
    else if (a == "--save" && (v = next())) save_dir = v;
    else if (a == "--report" && (v = next())) report_path = v;
    else if (a == "--rt" && (v = next())) sched.fifo_priority = std::atoi(v);
    else if (a == "--cpu" && (v = next())) sched.cpu = std::atoi(v);
    else if (a == "--load" && (v = next())) load_text = v;
    else {
      Usage(argv[0]);
      return 2;
    }
  }

  std::string err;
  jetson_imx296::tools::LoadSpec load;
  if (!load_text.empty() && !jetson_imx296::tools::LoadSpec::Parse(load_text, &load, &err)) {
    std::fprintf(stderr, "error: --load: %s\n", err.c_str());
    return 2;
  }
  if (!save_dir.empty()) std::filesystem::create_directories(save_dir);

  jetson_imx296::BufferAllocator* allocator = nullptr;
#ifdef JETSON_IMX296_HAVE_CUDA
  std::unique_ptr<jetson_imx296::gpu::CudaPinnedAllocator> cuda_alloc;
  if (use_cuda) {
    cuda_alloc = jetson_imx296::gpu::CudaPinnedAllocator::Create(0, &err);
    if (!cuda_alloc) {
      std::fprintf(stderr, "error: CUDA setup: %s\n", err.c_str());
      return 1;
    }
    allocator = cuda_alloc.get();
    std::printf("frames land in CUDA mapped pinned memory on %s\n",
                cuda_alloc->device_name().c_str());
  }
#else
  if (use_cuda) {
    std::fprintf(stderr, "error: --cuda: this build has no CUDA support\n");
    return 2;
  }
#endif

  std::vector<std::unique_ptr<PerCamera>> cams;
  for (const auto& n : im::FindCameras()) {
    if (only_port >= 0 && n.port != only_port) continue;
    auto pc = std::make_unique<PerCamera>();
    pc->cam = im::Imx296Camera::Open(n, &err);
    if (!pc->cam) {
      std::fprintf(stderr, "error: %s: %s\n", n.video.c_str(), err.c_str());
      return 1;
    }
    cams.push_back(std::move(pc));
  }
  if (cams.empty()) {
    std::fprintf(stderr, "error: no IMX296 camera%s (boot the imx296 entry; see "
                         "docs/install.md)\n",
                 only_port >= 0 ? " on that port" : "");
    return 1;
  }

  jetson_imx296::tools::LoadGenerator loadgen;
  if (!load.empty()) {
    loadgen.Start(load);
    std::printf("host load: %s\n", load.ToString().c_str());
  }

  std::mutex event_mu;
  for (auto& pcp : cams) {
    PerCamera* pc = pcp.get();
    im::StreamConfig cfg;
    cfg.controls = controls;
    cfg.allocator = allocator;
    cfg.mmap_buffers = use_mmap;
    cfg.thread_schedule = sched;
    cfg.on_event = [&event_mu](const std::string& e) {
      std::lock_guard<std::mutex> l(event_mu);
      std::printf("event: %s\n", e.c_str());
    };
#ifdef JETSON_IMX296_HAVE_CUDA
    std::shared_ptr<jetson_imx296::gpu::GpuFrameStats> gpu;
    if (use_cuda) {
      gpu = jetson_imx296::gpu::GpuFrameStats::Create(0, &err);
      if (!gpu) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
      }
    }
#endif
    cfg.on_frame = [pc, &save_dir
#ifdef JETSON_IMX296_HAVE_CUDA
                    , gpu, alloc = cuda_alloc.get()
#endif
    ](const im::Frame& f) {
      double gms = -1, gmean = 0;
#ifdef JETSON_IMX296_HAVE_CUDA
      if (gpu) {
        jetson_imx296::gpu::FrameStats st;
        float ms = 0;
        std::string e;
        if (gpu->ComputeRaw10(alloc->DevicePointer(f.data), f.width, f.height,
                              f.stride_bytes, &st, &ms, &e)) {
          gms = ms;
          gmean = st.Mean(f.width, f.height);
        }
      }
#endif
      std::lock_guard<std::mutex> l(pc->mu);
      pc->stamp_ns.push_back(Ns(f.timestamp));
      pc->latency_us.push_back((Ns(f.host_time) - Ns(f.timestamp)) / 1e3);
      if (gms >= 0) {
        pc->gpu_ms.push_back(gms);
        pc->last_mean = gmean;
      }
      if (!save_dir.empty() && !pc->saved && pc->stamp_ns.size() == 10) {
        const std::string base =
            save_dir + "/cam" + std::to_string(std::max(f.port, 0));
        std::vector<uint8_t> g8(size_t(f.width) * f.height);
        im::ToGray8(f.data, f.width, f.height, f.stride_bytes, g8.data(), f.width);
        std::vector<uint16_t> r10(size_t(f.width) * f.height);
        im::UnpackRaw10(f.data, f.width, f.height, f.stride_bytes, r10.data(),
                        f.width);
        pc->saved =
            im::WritePgm((base + ".pgm").c_str(), g8.data(), f.width, f.height,
                         f.width, 255) &&
            im::WritePgm((base + "_raw10.pgm").c_str(), r10.data(), f.width,
                         f.height, f.width * 2, 1023);
      }
    };
    const auto r = pc->cam->StartStreaming(cfg);
    if (!r.ok) {
      std::fprintf(stderr, "error: %s: %s\n", pc->cam->nodes().video.c_str(),
                   r.error.c_str());
      return 1;
    }
    const auto c = pc->cam->GetControls();
    if (c.ok)
      std::printf("%s %s: gain %lld (0.1 dB), exposure %lld us, %.3f fps, "
                  "stride %u, %s buffers\n",
                  im::PortName(pc->cam->nodes().port),
                  pc->cam->nodes().video.c_str(), (long long)*c.value.gain,
                  (long long)*c.value.exposure_us, *c.value.frame_rate,
                  pc->cam->format().stride_bytes,
                  use_mmap ? "mmap" : allocator ? allocator->Name() : "host");
  }

  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  for (auto& pc : cams) pc->cam->StopStreaming();
  loadgen.Stop();

  FILE* rep = nullptr;
  if (!report_path.empty()) {
    rep = std::fopen(report_path.c_str(), "w");
    if (rep)
      std::fprintf(rep,
                   "# imx296_stream report\nseconds = %.3f\ncuda = %s\nrt_priority "
                   "= %d\nload = \"%s\"\n",
                   seconds, use_cuda ? "true" : "false", sched.fifo_priority,
                   load.empty() ? "" : load.ToString().c_str());
  }
  int rc = 0;
  for (auto& pc : cams) {
    const auto& s = pc->cam->stats();
    std::lock_guard<std::mutex> l(pc->mu);
    std::vector<double> period_us;
    for (size_t i = 1; i < pc->stamp_ns.size(); ++i)
      period_us.push_back((pc->stamp_ns[i] - pc->stamp_ns[i - 1]) / 1e3);
    const Summary per = Summarize(period_us), lat = Summarize(pc->latency_us),
                  gpu = Summarize(pc->gpu_ms);
    const double fps = per.mean > 0 ? 1e6 / per.mean : 0;
    const char* port = im::PortName(pc->cam->nodes().port);
    std::printf("\n%s: %llu frames, %.4f fps, dropped %llu, missed %llu, VI "
                "errors %llu, stalls %llu\n",
                port, (unsigned long long)s.frames, fps,
                (unsigned long long)s.dropped, (unsigned long long)s.missed,
                (unsigned long long)s.error_frames, (unsigned long long)s.stalls);
    std::printf("  period  us: mean %.3f sd %.3f min %.3f max %.3f\n", per.mean,
                per.sd, per.min, per.max);
    std::printf("  latency us: p50 %.0f p99 %.0f max %.0f (dequeue - VI timestamp)\n",
                lat.p50, lat.p99, lat.max);
    if (!pc->gpu_ms.empty())
      std::printf("  gpu kernel ms: mean %.3f p99 %.3f max %.3f; last frame mean "
                  "%.1f (10-bit)\n",
                  gpu.mean, gpu.p99, gpu.max, pc->last_mean);
    if (pc->saved) std::printf("  saved %s/cam%d.pgm and _raw10.pgm\n",
                               save_dir.c_str(), std::max(pc->cam->nodes().port, 0));
    if (s.dropped || s.missed || s.error_frames || s.stalls || s.frames == 0) rc = 1;
    if (rep) {
      std::fprintf(rep,
                   "\n[camera.%s]\nvideo = \"%s\"\nframes = %llu\nfps = %.6f\n"
                   "dropped = %llu\nmissed = %llu\nvi_errors = %llu\nstalls = %llu\n"
                   "period_us = { mean = %.3f, sd = %.3f, min = %.3f, max = %.3f }\n"
                   "latency_us = { p50 = %.1f, p99 = %.1f, max = %.1f }\n",
                   port, pc->cam->nodes().video.c_str(),
                   (unsigned long long)s.frames, fps,
                   (unsigned long long)s.dropped, (unsigned long long)s.missed,
                   (unsigned long long)s.error_frames,
                   (unsigned long long)s.stalls, per.mean, per.sd, per.min,
                   per.max, lat.p50, lat.p99, lat.max);
      if (!pc->gpu_ms.empty())
        std::fprintf(rep, "gpu_kernel_ms = { mean = %.4f, p99 = %.4f, max = %.4f }\n",
                     gpu.mean, gpu.p99, gpu.max);
    }
  }
  if (rep) {
    std::fclose(rep);
    std::printf("\nreport: %s\n", report_path.c_str());
  }
  return rc;
}
