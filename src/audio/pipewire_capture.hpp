#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct plainroot_audio_capture;

namespace plainroot::audio {

struct AudioSnapshot {
  std::vector<float> waveform;
  std::vector<double> spectrum;
  std::uint32_t spectrum_channels = 0;
  std::uint64_t sequence = 0;
  std::uint64_t timestamp_ns = 0;
  bool silent = true;
  bool underrun = false;
};

class PipeWireCapture final {
 public:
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
  bool streaming() const;
  AudioSnapshot latest_snapshot() const;

 private:
  bool create(std::string* error);

  plainroot_audio_capture* capture_ = nullptr;
  std::uint32_t spectrum_bins_ = 2048;
  int autosensitivity_ = 1;
  double noise_reduction_ = 0.35;
  int low_cutoff_hz_ = 50;
  int high_cutoff_hz_ = 10000;
  std::uint32_t source_kind_ = 0;
  std::string source_node_name_;
  bool debug_ = false;
};

}  // namespace plainroot::audio
