#pragma once

#include <string>

namespace plainroot::audio {

enum class VisualizerLockResult {
  acquired,
  already_owned,
  held_by_other_process,
  unavailable,
};

class VisualizerProcessLock final {
 public:
  VisualizerProcessLock() = default;
  VisualizerProcessLock(const VisualizerProcessLock&) = delete;
  VisualizerProcessLock& operator=(const VisualizerProcessLock&) = delete;
  ~VisualizerProcessLock();

  VisualizerLockResult acquire(std::string* error);
  void release();
  bool owns_lock() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

}  // namespace plainroot::audio
