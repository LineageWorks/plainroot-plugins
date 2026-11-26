#include "pipewire_capture.hpp"

#include <array>

namespace plainroot::audio {

PipeWireCapture::~PipeWireCapture() {
  stop();
}

bool PipeWireCapture::configure_spectrum(std::size_t sample_count, int autosens,
                                         double noise_reduction,
                                         int low_cutoff, int high_cutoff,
                                         std::string* error) {
  if (capture_ != nullptr) {
    if (error != nullptr) *error = "spectrum options cannot change while capture is active";
    return false;
  }
  if (sample_count > PLAINROOT_AUDIO_MAX_SPECTRUM_BINS ||
      (autosens != 0 && autosens != 1) || low_cutoff < 1 ||
      high_cutoff <= low_cutoff || high_cutoff > 24000 ||
      noise_reduction < 0.0 || noise_reduction > 1.0) {
    if (error != nullptr) *error = "invalid Cava analyzer parameters";
    return false;
  }
  spectrum_bins_ = static_cast<std::uint32_t>(sample_count);
  autosensitivity_ = autosens;
  noise_reduction_ = noise_reduction;
  low_cutoff_hz_ = low_cutoff;
  high_cutoff_hz_ = high_cutoff;
  return true;
}

bool PipeWireCapture::configure_source(std::uint32_t kind,
                                       const char* node_name,
                                       std::string* error) {
  if (capture_ != nullptr) {
    if (error != nullptr)
      *error = "audio source cannot change while capture is active";
    return false;
  }
  if (kind > PLAINROOT_AUDIO_SOURCE_OUTPUT_MONITOR_NODE ||
      (kind != PLAINROOT_AUDIO_SOURCE_DEFAULT_OUTPUT_MONITOR &&
       (node_name == nullptr || node_name[0] == '\0'))) {
    if (error != nullptr) *error = "invalid PipeWire audio source options";
    return false;
  }
  source_kind_ = kind;
  source_node_name_ = node_name != nullptr ? node_name : "";
  return true;
}

bool PipeWireCapture::create(std::string* error) {
  plainroot_audio_options_v1 options{};
  if (plainroot_audio_options_default_v1(&options) != PLAINROOT_AUDIO_RESULT_OK) {
    if (error != nullptr) *error = "unable to initialize plainroot-audio options";
    return false;
  }
  options.spectrum_bins = spectrum_bins_;
  options.source_kind = static_cast<plainroot_audio_source_kind>(source_kind_);
  options.source_node_name = source_node_name_.empty()
                                 ? nullptr
                                 : source_node_name_.c_str();
  options.noise_reduction = noise_reduction_;
  options.low_cutoff_hz = static_cast<std::uint32_t>(low_cutoff_hz_);
  options.high_cutoff_hz = static_cast<std::uint32_t>(high_cutoff_hz_);
  options.autosensitivity = static_cast<std::uint32_t>(autosensitivity_);
  std::array<char, 512> message{};
  const auto result = plainroot_audio_capture_create_v1(
      &options, &capture_, message.data(), message.size());
  if (result != PLAINROOT_AUDIO_RESULT_OK) {
    if (error != nullptr) *error = message.data();
    return false;
  }
  plainroot_audio_capture_set_debug_v1(capture_, debug_ ? 1u : 0u);
  activity_fd_ = plainroot_audio_capture_activity_fd_v1(capture_);
  return true;
}

bool PipeWireCapture::start(std::string* error) {
  if (capture_ == nullptr && !create(error)) return false;
  std::array<char, 512> message{};
  const auto result = plainroot_audio_capture_start_v1(
      capture_, message.data(), message.size());
  if (result == PLAINROOT_AUDIO_RESULT_OK) return true;
  if (error != nullptr) *error = message.data();
  return false;
}

void PipeWireCapture::stop() {
  if (capture_ == nullptr) return;
  plainroot_audio_capture_stop_v1(capture_);
  plainroot_audio_capture_destroy_v1(capture_);
  capture_ = nullptr;
  activity_fd_ = -1;
}

bool PipeWireCapture::read(AudioSnapshot& result, bool waveform) const {
  if (capture_ == nullptr) return false;
  result.waveform.resize(waveform ? PLAINROOT_AUDIO_WAVEFORM_FRAMES : 0);
  result.spectrum.resize(spectrum_bins_ * 2u);
  plainroot_audio_snapshot_v1 snapshot{};
  snapshot.struct_size = sizeof(snapshot);
  if (plainroot_audio_capture_read_v1(
          capture_, nullptr, 0, waveform ? result.waveform.data() : nullptr,
          result.waveform.size(), spectrum_bins_ != 0 ? result.spectrum.data() : nullptr,
          result.spectrum.size(),
          &snapshot) != PLAINROOT_AUDIO_RESULT_OK)
    return false;
  if (waveform) result.waveform.resize(snapshot.waveform_frames);
  result.spectrum.resize(snapshot.spectrum_bins * snapshot.spectrum_channels);
  result.spectrum_channels = snapshot.spectrum_channels;
  return true;
}

plainroot_audio_snapshot_v1 PipeWireCapture::metadata() const {
  plainroot_audio_snapshot_v1 snapshot{};
  snapshot.struct_size = sizeof(snapshot);
  if (capture_ != nullptr)
    (void)plainroot_audio_capture_read_v1(
        capture_, nullptr, 0, nullptr, 0, nullptr, 0, &snapshot);
  return snapshot;
}

}  // namespace plainroot::audio
