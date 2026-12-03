#include "../src/plugins/plugin_loader.hpp"

#include <plainroot/audio/audio.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace {

int created_surfaces = 0;
int destroyed_surfaces = 0;
bool expected_sound_visualizer = false;
int canvas_theme_callback_calls = 0;

double linear_srgb_component(double component) {
  const double bounded = std::clamp(component, 0.0, 1.0);
  return bounded <= 0.04045
      ? bounded / 12.92
      : std::pow((bounded + 0.055) / 1.055, 2.4);
}

double relative_luminance(double red, double green, double blue) {
  return 0.2126 * linear_srgb_component(red) +
         0.7152 * linear_srgb_component(green) +
         0.0722 * linear_srgb_component(blue);
}

double contrast_ratio(double first, double second) {
  const double lighter = std::max(first, second);
  const double darker = std::min(first, second);
  return (lighter + 0.05) / (darker + 0.05);
}

std::uint32_t output_count(const plainroot_plugin_host_v1*) { return 1; }

std::uint32_t no_outputs(const plainroot_plugin_host_v1*) { return 0; }

int get_output(const plainroot_plugin_host_v1*, std::uint32_t index,
               plainroot_plugin_output_v1* output) {
  if (index != 0 || output == nullptr) return 0;
  output->global_name = 7;
  output->name = "test-output";
  output->width = 1920;
  output->height = 1080;
  output->scale = 1;
  return 1;
}

int create_surface(const plainroot_plugin_host_v1*, const char*, const char*,
                   std::uint32_t output_global,
                   const plainroot_plugin_surface_options_v1* options,
                   plainroot_plugin_surface_v1* surface) {
  if (output_global != 7 || options == nullptr ||
      options->layer != (expected_sound_visualizer
                             ? PLAINROOT_PLUGIN_LAYER_BOTTOM
                             : PLAINROOT_PLUGIN_LAYER_BACKGROUND) ||
      options->width != (expected_sound_visualizer ? 0u : 480u) ||
      options->height != (expected_sound_visualizer ? 0u : 80u) ||
      surface == nullptr)
    return 0;
  surface->handle = std::malloc(1);
  if (surface->handle != nullptr) ++created_surfaces;
  return surface->handle != nullptr;
}

void destroy_surface(const plainroot_plugin_host_v1*, plainroot_plugin_surface_v1* surface) {
  if (surface == nullptr) return;
  std::free(surface->handle);
  surface->handle = nullptr;
  ++destroyed_surfaces;
}

int get_canvas_theme(const plainroot_plugin_host_v1*,
                     plainroot_plugin_canvas_theme_v1* theme) {
  if (theme == nullptr || theme->struct_size < sizeof(*theme)) return 0;
  ++canvas_theme_callback_calls;
  theme->flags = 0;
  const float colors[PLAINROOT_PLUGIN_CANVAS_THEME_COLOR_COUNT][4] = {
      {0.96F, 0.96F, 0.96F, 1.0F},
      {0.95F, 0.95F, 0.95F, 1.0F},
      {0.90F, 0.90F, 0.90F, 1.0F},
      {0.04F, 0.04F, 0.04F, 1.0F},
      {0.20F, 0.20F, 0.20F, 1.0F},
      {0.05F, 0.10F, 0.70F, 1.0F},
      {1.00F, 1.00F, 1.00F, 1.0F},
      {0.10F, 0.20F, 0.70F, 1.0F},
      {0.65F, 0.05F, 0.05F, 1.0F},
  };
  std::copy(&colors[0][0], &colors[0][0] +
                PLAINROOT_PLUGIN_CANVAS_THEME_COLOR_COUNT * 4,
            &theme->colors[0][0]);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2 || argc == 3 || argc == 4);
  const bool sound_visualizer = argc >= 3;
  const bool legacy_host = argc == 4 &&
      std::strcmp(argv[3], "--legacy-host") == 0;
  const bool accent_red_override = argc == 4 &&
      std::strcmp(argv[3], "--accent-red-override") == 0;
  const char* view_path = argc == 4 && !legacy_host && !accent_red_override
      ? argv[3]
      : nullptr;
  const bool waveform_view = view_path != nullptr;
  const bool spectrum_waves_view = waveform_view &&
      std::strstr(view_path, "spectrum_waves.lua") != nullptr;
  assert(!waveform_view || sound_visualizer);
  expected_sound_visualizer = sound_visualizer;
  plainroot::plugins::PluginRegistry registry;
  std::string error;
  assert(registry.load(argv[1], &error));
  assert(error.empty());
  assert(registry.size() == 1);
  const auto* module = registry.find(sound_visualizer ? "sound-visualizer" : "test-plugin");
  assert(module != nullptr);
  assert(module->descriptor().view_count == 1);
  assert(std::string(module->descriptor().views[0].id) ==
         (sound_visualizer ? "bars" : "test-view"));

  plainroot_plugin_host_v1 host{};
  host.abi_version = PLAINROOT_PLUGIN_ABI_VERSION;
  host.struct_size = legacy_host
      ? offsetof(plainroot_plugin_host_v1, get_canvas_theme) : sizeof(host);
  host.output_count = output_count;
  host.get_output = get_output;
  host.create_surface = create_surface;
  host.destroy_surface = destroy_surface;
  host.get_canvas_theme = get_canvas_theme;
  auto invalid_settings_instance = module->create(&host, &error);
  assert(invalid_settings_instance != nullptr);
  error.clear();
  assert(!invalid_settings_instance->configure({{"", "value"}}, &error));
  assert(error.find("setting key") != std::string::npos);
  auto instance = module->create(&host, &error);
  assert(instance != nullptr);
  std::map<std::string, std::string> settings;
  if (waveform_view) settings.emplace("view", view_path);
  if (accent_red_override) settings.emplace("color_r", "0.9");
  if (waveform_view) {
    settings.emplace("opacity", "0.375");
    settings.emplace("stroke_width", "7.5");
  }
  assert(instance->configure(settings, &error));
  assert(instance->create_views(&host, &error));
  assert(instance->view_count() == 1);
  double spectrum[48] = {};
  float waveform[PLAINROOT_AUDIO_WAVEFORM_FRAMES] = {};
  for (std::size_t index = 0; index < 48; ++index)
    spectrum[index] = static_cast<double>(index % 24) / 24.0;
  for (std::size_t index = 0; index < PLAINROOT_AUDIO_WAVEFORM_FRAMES; ++index)
    waveform[index] = static_cast<float>(std::sin(index * 0.05));
  const plainroot_plugin_frame_v1 frame = {
      sizeof(plainroot_plugin_frame_v1), 42, 0.5,
      sound_visualizer ? spectrum : nullptr, sound_visualizer ? 48u : 0u,
      sound_visualizer ? 2u : 0u,
      waveform_view ? waveform : nullptr,
      waveform_view ? PLAINROOT_AUDIO_WAVEFORM_FRAMES : 0u};
  assert(instance->update(frame, &error));
  plainroot::render::CommandListV2 commands;
  assert(instance->render(frame, &commands, &error));
  if (sound_visualizer) {
    // bars.lua emits 24 bars; the waveform views consume PCM samples instead.
    assert(commands.size() > 0);
    if (!waveform_view) assert(commands.size() == 24);
    for (std::size_t index = 0; index < commands.size(); ++index) {
      plainroot::render::CommandV2 command{};
      assert(commands.get(index, &command));
      const bool polyline = command.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE;
      assert(command.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE || polyline);
      assert(command.base.target_id == 7);
      assert(command.base.user_tag != nullptr);
      if (polyline) {
        assert(waveform_view);
        assert(command.base.bar_count > 2);
        assert(command.base.spectrum_count == command.base.bar_count * 6);
        assert(command.base.spectrum != nullptr);
        assert(command.base.corner_radius == 7.5F);
        for (std::uint32_t point = 0; point < command.base.bar_count; ++point)
          assert(command.base.spectrum[point * 6 + 5] == 0.375);
        if (waveform_view && !spectrum_waves_view) {
          const double background_luminance =
              relative_luminance(0.96, 0.96, 0.96);
          const double expected_luminance =
              relative_luminance(0.05, 0.10, 0.70);
          for (std::uint32_t point = 0; point < command.base.bar_count; ++point) {
            const double* vertex = command.base.spectrum + point * 6;
            assert(std::abs(vertex[2] - 0.05) < 0.001);
            assert(std::abs(vertex[3] - 0.10) < 0.001);
            assert(std::abs(vertex[4] - 0.70) < 0.001);
            assert(contrast_ratio(expected_luminance,
                                  background_luminance) > 3.0);
          }
        }
        if (spectrum_waves_view) {
          const double background_luminance =
              relative_luminance(0.96, 0.96, 0.96);
          for (std::uint32_t point = 0; point < command.base.bar_count; ++point) {
            const double* vertex = command.base.spectrum + point * 6;
            assert(vertex[5] > 0.0);
            const double vertex_luminance =
                relative_luminance(vertex[2], vertex[3], vertex[4]);
            assert(contrast_ratio(vertex_luminance, background_luminance) > 3.0);
          }
        }
      } else {
        assert(command.base.width > 0.0F);
        assert(command.base.height > 0.0F);
        assert(command.base.color[3] == (waveform_view ? 0.375F : 1.0F));
        if (legacy_host) {
          assert(std::abs(command.base.color[0] - 0.25F) < 0.001F);
          assert(std::abs(command.base.color[1] - 0.80F) < 0.001F);
          assert(std::abs(command.base.color[2] - 1.00F) < 0.001F);
        } else if (accent_red_override) {
          assert(std::abs(command.base.color[0] - 0.90F) < 0.001F);
          assert(std::abs(command.base.color[1] - 0.10F) < 0.001F);
          assert(std::abs(command.base.color[2] - 0.70F) < 0.001F);
        } else {
          assert(std::abs(command.base.color[0] - 0.05F) < 0.001F);
          assert(std::abs(command.base.color[1] - 0.10F) < 0.001F);
          assert(std::abs(command.base.color[2] - 0.70F) < 0.001F);
        }
      }
    }
  } else {
    assert(commands.size() == 1);
    plainroot::render::CommandV2 command{};
    assert(commands.get(0, &command));
    assert(command.base.type == PLAINROOT_RENDER_COMMAND_TEXT);
    assert(std::strcmp(command.base.text, "PlainrootDE") == 0);
    assert(command.base.font_size == 24.0F);
  }
  if (waveform_view && (spectrum_waves_view || std::strstr(view_path, "wave_line.lua"))) {
    settings["gain"] = "0";
    assert(instance->configure(settings, &error));
    plainroot::render::CommandListV2 quiet;
    assert(instance->render(frame, &quiet, &error));
    plainroot::render::CommandV2 baseline{};
    assert(quiet.size() == 1 && quiet.get(0, &baseline));
    assert(baseline.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE);
    assert(baseline.base.height == 7.5F && baseline.base.color[3] == 0.375F);
  }
  if (sound_visualizer)
    assert(legacy_host ? canvas_theme_callback_calls == 0
                       : canvas_theme_callback_calls > 0);
  instance.reset();
  assert(created_surfaces == 1);
  assert(destroyed_surfaces == 1);
  plainroot::render::CommandList invalid_commands;
  plainroot::render::Command invalid_rectangle{};
  invalid_rectangle.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
  invalid_rectangle.width = 0.0F;
  invalid_rectangle.height = 10.0F;
  assert(!invalid_commands.emit(invalid_rectangle));
  plainroot::render::Command clipped_rectangle{};
  clipped_rectangle.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
  clipped_rectangle.width = 10.0F;
  clipped_rectangle.height = 10.0F;
  clipped_rectangle.has_clip = true;
  clipped_rectangle.clip_width = 0.0F;
  clipped_rectangle.clip_height = 10.0F;
  assert(!invalid_commands.emit(clipped_rectangle));

  plainroot_plugin_host_v1 empty_host{};
  empty_host.abi_version = PLAINROOT_PLUGIN_ABI_VERSION;
  empty_host.struct_size = sizeof(empty_host);
  empty_host.output_count = no_outputs;
  empty_host.get_output = get_output;
  error.clear();
  const std::vector<plainroot::plugins::PluginModuleSpec> plugins = {{argv[1], {}}};
  auto failed_runtime = plainroot::plugins::PluginRuntime::prepare(
      plugins, &empty_host, &error);
  assert(failed_runtime == nullptr);
  assert(error.find("view creation failed") != std::string::npos);

  assert(!registry.load(argv[1], &error));
  assert(error == (sound_visualizer ? "duplicate plugin id: sound-visualizer"
                                    : "duplicate plugin id: test-plugin"));
  return 0;
}
