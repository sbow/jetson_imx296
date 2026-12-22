// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
#include "jetson_imx296/core/realtime.h"

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include <cerrno>
#include <cstring>

namespace jetson_imx296 {

bool ApplyToCurrentThread(const ThreadSchedule& schedule, std::string* error) {
  std::string errors;
  if (schedule.fifo_priority != 0) {
    sched_param param{};
    int policy = SCHED_OTHER;
    if (schedule.fifo_priority > 0) {
      policy = SCHED_FIFO;
      param.sched_priority = schedule.fifo_priority;
    }
    if (int rc = pthread_setschedparam(pthread_self(), policy, &param);
        rc != 0)
      errors += (policy == SCHED_FIFO
                     ? "SCHED_FIFO " + std::to_string(schedule.fifo_priority)
                     : std::string("SCHED_OTHER")) +
                ": " + std::strerror(rc);
  }
  if (schedule.cpu >= 0) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(schedule.cpu, &set);
    if (int rc = pthread_setaffinity_np(pthread_self(), sizeof set, &set);
        rc != 0)
      errors += (errors.empty() ? "" : "; ") + std::string("pin to cpu ") +
                std::to_string(schedule.cpu) + ": " + std::strerror(rc);
  }
  if (!errors.empty() && error != nullptr) *error = errors;
  return errors.empty();
}

bool LockProcessMemory(std::string* error) {
  if (mlockall(MCL_CURRENT | MCL_FUTURE) == 0) return true;
  if (error != nullptr) *error = std::string("mlockall: ") + std::strerror(errno);
  return false;
}

std::string DescribeCurrentThread() {
  int policy = 0;
  sched_param param{};
  pthread_getschedparam(pthread_self(), &policy, &param);
  std::string out = policy == SCHED_FIFO ? "SCHED_FIFO "
                    : policy == SCHED_RR ? "SCHED_RR "
                                         : "SCHED_OTHER";
  if (policy == SCHED_FIFO || policy == SCHED_RR)
    out += std::to_string(param.sched_priority);
  cpu_set_t set;
  CPU_ZERO(&set);
  if (pthread_getaffinity_np(pthread_self(), sizeof set, &set) == 0) {
    const int n = CPU_COUNT(&set);
    if (n == 1) {
      for (int c = 0; c < CPU_SETSIZE; ++c)
        if (CPU_ISSET(c, &set)) out += ", cpu " + std::to_string(c);
    } else {
      out += ", " + std::to_string(n) + " cpus";
    }
  }
  return out;
}

}  // namespace jetson_imx296
