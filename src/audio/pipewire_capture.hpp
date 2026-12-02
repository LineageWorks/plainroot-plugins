#pragma once

#include <plainroot/audio/audio.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace plainroot::audio {

struct AudioSnapshot {
  std::vector<float> waveform;
  std::vector<double> spectrum;
  std::uint32_t spectrum_channels = 0;
};

class PipeWireCapture final {
 public:
  static constexpr std::uint32_t default_spectrum_bins = 1024;

  PipeWireCapture() = default;
  PipeWireCapture(const PipeWireCapture&) = delete;
  PipeWireCapture& operator=(const PipeWireCapture&) = delete;
  ~PipeWireCapture();

  bool start(std::string* error);
  bool configure_spectrum(std::size_t sample_count, int autosens,
                          double noise_reduction, int low_cutoff,
                          int high_cutoff, std::string* error);
  bool configure_source(std::uint32_t kind, const char* node_name,
                        std::string* error);
  void stop();
  void set_debug(bool enabled) { debug_ = enabled; }
  int activity_fd() const { return activity_fd_; }
  plainroot_audio_snapshot_v1 metadata() const;
  bool read(AudioSnapshot& result, bool waveform) const;

 private:
  bool create(std::string* error);

  plainroot_audio_capture* capture_ = nullptr;
  int activity_fd_ = -1;
  std::uint32_t spectrum_bins_ = default_spectrum_bins;
  int autosensitivity_ = 1;
  double noise_reduction_ = 0.35;
  int low_cutoff_hz_ = 50;
  int high_cutoff_hz_ = 10000;
  std::uint32_t source_kind_ = 0;
  std::string source_node_name_;
  bool debug_ = false;
};

}  // namespace plainroot::audio
