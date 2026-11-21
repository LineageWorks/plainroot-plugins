#include "visualizer_process_lock.hpp"

#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

namespace plainroot::audio {

VisualizerProcessLock::~VisualizerProcessLock() { release(); }

VisualizerLockResult VisualizerProcessLock::acquire(std::string* error) {
  if (fd_ >= 0) return VisualizerLockResult::already_owned;
  const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
  if (runtime_dir == nullptr || runtime_dir[0] != '/') {
    if (error != nullptr)
      *error = "XDG_RUNTIME_DIR is unavailable for visualizer ownership";
    return VisualizerLockResult::unavailable;
  }

  const std::string path = std::string(runtime_dir) +
                           "/plainroot-audio-visualizer.lock";
  const int fd = open(path.c_str(), O_CREAT | O_CLOEXEC | O_RDWR | O_NOFOLLOW,
                      S_IRUSR | S_IWUSR);
  if (fd < 0) {
    if (error != nullptr)
      *error = "unable to open visualizer ownership lock: " +
               std::string(std::strerror(errno));
    return VisualizerLockResult::unavailable;
  }
  struct stat info {};
  if (fstat(fd, &info) != 0) {
    const int saved_errno = errno;
    close(fd);
    if (error != nullptr)
      *error = "unable to validate visualizer ownership lock: " +
               std::string(std::strerror(saved_errno));
    return VisualizerLockResult::unavailable;
  }
  if (!S_ISREG(info.st_mode) || info.st_uid != geteuid()) {
    close(fd);
    if (error != nullptr)
      *error = "visualizer ownership lock has unexpected ownership or type";
    return VisualizerLockResult::unavailable;
  }
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    const int saved_errno = errno;
    close(fd);
    if (saved_errno == EWOULDBLOCK || saved_errno == EAGAIN)
      return VisualizerLockResult::held_by_other_process;
    if (error != nullptr)
      *error = "unable to acquire visualizer ownership lock: " +
               std::string(std::strerror(saved_errno));
    return VisualizerLockResult::unavailable;
  }
  fd_ = fd;
  return VisualizerLockResult::acquired;
}

void VisualizerProcessLock::release() {
  if (fd_ < 0) return;
  (void)flock(fd_, LOCK_UN);
  close(fd_);
  fd_ = -1;
}

}  // namespace plainroot::audio
