// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file realtime.h
/// @brief Scheduling controls for latency-critical threads (Linux).
///
/// On a loaded host, a thread under the default scheduler (SCHED_OTHER) can
/// wait milliseconds for a CPU after its USB transfer completes. SCHED_FIFO
/// lets it preempt every normal thread; pinning keeps it off busy cores and
/// keeps its cache warm. Both need CAP_SYS_NICE (root, or an rtprio limit in
/// /etc/security/limits.conf).
///
/// Device-agnostic and CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_CORE_REALTIME_H_
#define JETSON_IMX296_CORE_REALTIME_H_

#include <string>

namespace jetson_imx296 {

/// How a thread should be scheduled. The default changes nothing.
struct ThreadSchedule {
  /// SCHED_FIFO priority 1-99; 0 = leave the policy as it is. A negative
  /// value switches back to SCHED_OTHER (e.g. for threads created by a
  /// SCHED_FIFO thread, which inherit its policy).
  int fifo_priority = 0;
  int cpu = -1;  ///< Pin to this CPU; -1 = leave the affinity as it is.

  bool IsDefault() const { return fifo_priority == 0 && cpu < 0; }
};

/// Applies @p schedule to the calling thread. Returns false and fills
/// @p error (e.g. "SCHED_FIFO 50: Operation not permitted") if any part
/// failed; parts that succeeded stay applied.
bool ApplyToCurrentThread(const ThreadSchedule& schedule, std::string* error);

/// Locks all current and future pages of the process in RAM (mlockall), so
/// a latency-critical path never takes a page fault to swap or a lazily
/// mapped page. Returns false and fills @p error on failure.
bool LockProcessMemory(std::string* error);

/// One line describing the calling thread's policy, priority and CPU set,
/// e.g. "SCHED_FIFO 50, cpus 3".
std::string DescribeCurrentThread();

}  // namespace jetson_imx296

#endif  // JETSON_IMX296_CORE_REALTIME_H_
