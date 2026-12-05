#include "sound_visualizer_embed.h"

#include <plainroot/audio_visualizer/visualizer.h>
#include <plainroot/audio/audio.h>
#include <plainroot/canvas_lua/canvas.h>
#include <plainroot/core/filesystem.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VISUALIZER_PATH_CAPACITY 4096

enum visualizer_theme_color_role {
  VISUALIZER_THEME_CANVAS = 0,
  VISUALIZER_THEME_SURFACE = 1,
  VISUALIZER_THEME_SURFACE_VARIANT = 2,
  VISUALIZER_THEME_TEXT_PRIMARY = 3,
  VISUALIZER_THEME_TEXT_SECONDARY = 4,
  VISUALIZER_THEME_ACCENT = 5,
  VISUALIZER_THEME_ON_ACCENT = 6,
  VISUALIZER_THEME_FOCUS = 7,
  VISUALIZER_THEME_DANGER = 8,
};

#ifndef PLAINROOT_AUDIO_VISUALIZER_VIEWS_DIR
#define PLAINROOT_AUDIO_VISUALIZER_VIEWS_DIR \
  "/usr/share/plainroot-audio-visualizer/views"
#endif
#ifndef PLAINROOT_AUDIO_VISUALIZER_VIEWS_SOURCE_DIR
#define PLAINROOT_AUDIO_VISUALIZER_VIEWS_SOURCE_DIR ""
#endif

struct visualizer_state {
  plainroot_audio_visualizer* audio_visualizer;
  plainroot_canvas_lua_view* lua_view;
  char output_name[128];
  char view_name[VISUALIZER_PATH_CAPACITY];
  uint32_t bar_count;
  uint32_t requested_bar_count;
  int waveform_only;
  float gain;
  float stroke_width;
  float opacity;
  float gap;
  float corner_radius;
  float color[4];
  uint32_t color_configured_mask;
  float x;
  float y;
  float width;
  float height;
  int centered;
};

struct visualizer_view {
  const plainroot_plugin_host_v1* host;
  void* surface_handle;
  uint32_t output_global;
  uint32_t output_width;
  uint32_t output_height;
};

static float number_setting(const char* value, float fallback) {
  if (value == NULL || value[0] == '\0') return fallback;
  char* end = NULL;
  const float result = strtof(value, &end);
  return end != value && *end == '\0' && isfinite(result) ? result : fallback;
}

static double linear_srgb_component(float component) {
  const double bounded = fmin(1.0, fmax(0.0, (double)component));
  return bounded <= 0.04045
      ? bounded / 12.92
      : pow((bounded + 0.055) / 1.055, 2.4);
}

static double relative_luminance(const float rgba[4]) {
  return 0.2126 * linear_srgb_component(rgba[0]) +
         0.7152 * linear_srgb_component(rgba[1]) +
         0.0722 * linear_srgb_component(rgba[2]);
}

static void set_theme_color(plainroot_canvas_lua_context_v1* context,
                            uint32_t role, const float rgba[4]) {
  memcpy(context->theme.colors[role], rgba,
         sizeof(context->theme.colors[role]));
}

static void set_visualizer_theme(plainroot_canvas_lua_context_v1* context,
                                 const struct visualizer_state* state,
                                 const plainroot_plugin_host_v1* host) {
  const size_t callback_end = offsetof(plainroot_plugin_host_v1,
                                       get_canvas_theme) +
      sizeof(plainroot_plugin_get_canvas_theme_fn);
  if (host != NULL && host->struct_size >= callback_end &&
      host->get_canvas_theme != NULL) {
    plainroot_plugin_canvas_theme_v1 theme = {0};
    theme.struct_size = sizeof(theme);
    if (host->get_canvas_theme(host, &theme)) {
      context->theme.flags = theme.flags;
      memcpy(context->theme.colors, theme.colors,
             sizeof(context->theme.colors));
      if (state->color_configured_mask != 0) {
        for (size_t channel = 0; channel < 4; ++channel)
          if ((state->color_configured_mask & (1u << channel)) != 0)
            context->theme.colors[VISUALIZER_THEME_ACCENT][channel] =
                state->color[channel];
        const double accent_luminance =
            relative_luminance(
                context->theme.colors[VISUALIZER_THEME_ACCENT]);
        const double black_contrast = (accent_luminance + 0.05) / 0.05;
        const double white_contrast = 1.05 / (accent_luminance + 0.05);
        const float foreground =
            black_contrast >= white_contrast ? 0.0F : 1.0F;
        for (size_t channel = 0; channel < 3; ++channel)
          context->theme.colors[VISUALIZER_THEME_ON_ACCENT][channel] =
              foreground;
        context->theme.colors[VISUALIZER_THEME_ON_ACCENT][3] = 1.0F;
      }
      return;
    }
  }

  /* Supply a complete dark semantic palette so Canvas views never see
   * transparent roles when the host has no valid snapshot. */
  static const float canvas[4] = {0.015F, 0.020F, 0.040F, 1.0F};
  static const float surface[4] = {0.075F, 0.090F, 0.130F, 1.0F};
  static const float surface_variant[4] = {0.120F, 0.150F, 0.210F, 1.0F};
  static const float text_primary[4] = {0.940F, 0.950F, 0.980F, 1.0F};
  static const float text_secondary[4] = {0.690F, 0.730F, 0.810F, 1.0F};
  static const float focus[4] = {1.000F, 0.780F, 0.320F, 1.0F};
  static const float danger[4] = {1.000F, 0.400F, 0.440F, 1.0F};
  /* Black and white are compared against the configured accent so the
   * foreground role remains legible for either light or dark accent colors. */
  const double accent_luminance = relative_luminance(state->color);
  const double black_contrast = (accent_luminance + 0.05) / 0.05;
  const double white_contrast = 1.05 / (accent_luminance + 0.05);
  const float foreground = black_contrast >= white_contrast ? 0.0F : 1.0F;
  const float readable_on_accent[4] = {
      foreground, foreground, foreground, 1.0F};
  context->theme.flags = PLAINROOT_CANVAS_LUA_THEME_DARK;
  set_theme_color(context, VISUALIZER_THEME_CANVAS, canvas);
  set_theme_color(context, VISUALIZER_THEME_SURFACE, surface);
  set_theme_color(context, VISUALIZER_THEME_SURFACE_VARIANT, surface_variant);
  set_theme_color(context, VISUALIZER_THEME_TEXT_PRIMARY, text_primary);
  set_theme_color(context, VISUALIZER_THEME_TEXT_SECONDARY, text_secondary);
  set_theme_color(context, VISUALIZER_THEME_ACCENT, state->color);
  set_theme_color(context, VISUALIZER_THEME_ON_ACCENT, readable_on_accent);
  set_theme_color(context, VISUALIZER_THEME_FOCUS, focus);
  set_theme_color(context, VISUALIZER_THEME_DANGER, danger);
}

static int is_regular_file(const char* path) {
  if (path == NULL || path[0] == '\0') return 0;
  plainroot_core_fs_path_v1 filesystem_path = {0};
  filesystem_path.struct_size = sizeof(filesystem_path);
  filesystem_path.data = path;
  filesystem_path.size = strlen(path);
  plainroot_core_fs_metadata_v1 metadata = {0};
  metadata.struct_size = sizeof(metadata);
  plainroot_core_fs_error_v1 error = {0};
  error.struct_size = sizeof(error);
  return plainroot_core_fs_stat_v1(
             &filesystem_path, PLAINROOT_CORE_FS_STAT_FOLLOW_SYMLINKS,
             &metadata, &error) == PLAINROOT_CORE_FS_OK &&
         metadata.kind == PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE;
}

static void* create_instance(const plainroot_plugin_host_v1* host) {
  (void)host;
  struct visualizer_state* state = calloc(1, sizeof(*state));
  if (state == NULL) return NULL;
  plainroot_audio_visualizer_options_v1 visualizer_options = {0};
  if (plainroot_audio_visualizer_options_default_v1(&visualizer_options) !=
      PLAINROOT_AUDIO_VISUALIZER_RESULT_OK) {
    free(state);
    return NULL;
  }
  state->audio_visualizer =
      plainroot_audio_visualizer_create_v1(&visualizer_options);
  plainroot_canvas_lua_options_v1 lua_options = {0};
  lua_options.struct_size = sizeof(lua_options);
  if (state->audio_visualizer == NULL ||
      plainroot_canvas_lua_options_default_v1(&lua_options) !=
          PLAINROOT_CANVAS_LUA_RESULT_OK) {
    plainroot_audio_visualizer_destroy(state->audio_visualizer);
    free(state);
    return NULL;
  }
  state->lua_view = plainroot_canvas_lua_view_create_v1(&lua_options);
  if (state->lua_view == NULL) {
    plainroot_audio_visualizer_destroy(state->audio_visualizer);
    free(state);
    return NULL;
  }
  state->bar_count = 24;
  state->gain = 1.0F;
  state->opacity = 1.0F;
  strcpy(state->view_name, "bars");
  state->gap = 4.0F;
  state->corner_radius = 6.0F;
  state->color[0] = 0.25F;
  state->color[1] = 0.8F;
  state->color[2] = 1.0F;
  state->color[3] = 1.0F;
  state->x = -1.0F;
  state->y = -1.0F;
  state->width = 860.0F;
  state->height = 200.0F;
  state->centered = 1;
  return state;
}

static void destroy_instance(void* instance) {
  struct visualizer_state* state = instance;
  if (state == NULL) return;
  plainroot_audio_visualizer_destroy(state->audio_visualizer);
  plainroot_canvas_lua_view_destroy(state->lua_view);
  free(state);
}

static int configure_instance(void* instance,
                              const plainroot_plugin_setting_v1* settings,
                              uint32_t count) {
  struct visualizer_state* state = instance;
  if (state == NULL) return 0;
  for (uint32_t i = 0; i < count; ++i) {
    const char* key = settings[i].key;
    const char* value = settings[i].value;
    if (key == NULL || value == NULL) return 0;
    /* These settings configure the host-owned Cava analyzer. */
    if (strcmp(key, "sample_count") == 0 ||
        strcmp(key, "spectrum_autosens") == 0 ||
        strcmp(key, "spectrum_noise_reduction") == 0 ||
        strcmp(key, "spectrum_low_cutoff") == 0 ||
        strcmp(key, "spectrum_high_cutoff") == 0) {
      continue;
    } else if (strcmp(key, "output") == 0) {
      if (strlen(value) >= sizeof(state->output_name)) return 0;
      strcpy(state->output_name, value);
    } else if (strcmp(key, "view") == 0) {
      if (value[0] == '\0' || strlen(value) >= sizeof(state->view_name) ||
          (value[0] != '/' && strchr(value, '/') != NULL))
        return 0;
      strcpy(state->view_name, value);
    } else if (strcmp(key, "bar_count") == 0) {
      const float number = number_setting(value, 0.0F);
      if (number < 1.0F ||
          number > (float)PLAINROOT_AUDIO_VISUALIZER_MAX_BARS) return 0;
      state->bar_count = (uint32_t)number;
    } else if (strcmp(key, "gain") == 0) {
      state->gain = number_setting(value, -1.0F);
      if (state->gain < 0.0F || state->gain > 10.0F) return 0;
    } else if (strcmp(key, "stroke_width") == 0) {
      state->stroke_width = number_setting(value, -1.0F);
      if (state->stroke_width < 1.0F || state->stroke_width > 32.0F) return 0;
    } else if (strcmp(key, "opacity") == 0) {
      state->opacity = number_setting(value, -1.0F);
      if (state->opacity < 0.0F || state->opacity > 1.0F) return 0;
    } else if (strcmp(key, "gap") == 0) {
      state->gap = number_setting(value, -1.0F);
      if (state->gap < 0.0F || state->gap > 256.0F) return 0;
    } else if (strcmp(key, "corner_radius") == 0) {
      state->corner_radius = number_setting(value, -1.0F);
      if (state->corner_radius < 0.0F || state->corner_radius > 256.0F) return 0;
    } else if (strcmp(key, "color_r") == 0) {
      state->color[0] = number_setting(value, -1.0F);
      state->color_configured_mask |= 1u << 0;
    } else if (strcmp(key, "color_g") == 0) {
      state->color[1] = number_setting(value, -1.0F);
      state->color_configured_mask |= 1u << 1;
    } else if (strcmp(key, "color_b") == 0) {
      state->color[2] = number_setting(value, -1.0F);
      state->color_configured_mask |= 1u << 2;
    } else if (strcmp(key, "color_a") == 0) {
      state->color[3] = number_setting(value, -1.0F);
      state->color_configured_mask |= 1u << 3;
    } else if (strcmp(key, "x") == 0) {
      state->x = number_setting(value, -1.0F);
      state->centered = 0;
    } else if (strcmp(key, "y") == 0) {
      state->y = number_setting(value, -1.0F);
      state->centered = 0;
    } else if (strcmp(key, "width") == 0) {
      state->width = number_setting(value, -1.0F);
    } else if (strcmp(key, "height") == 0) {
      state->height = number_setting(value, -1.0F);
    } else if (strcmp(key, "center") == 0) {
      state->centered = strcmp(value, "true") == 0 || strcmp(value, "1") == 0;
    } else {
      return 0;
    }
  }
  for (size_t i = 0; i < 4; ++i)
    if (!isfinite(state->color[i]) || state->color[i] < 0.0F || state->color[i] > 1.0F)
      return 0;
  if (!isfinite(state->width) || state->width <= 0.0F ||
      !isfinite(state->height) || state->height <= 0.0F ||
      (state->centered == 0 &&
       (!isfinite(state->x) || !isfinite(state->y) || state->x < 0.0F ||
        state->y < 0.0F)))
    return 0;
  char resolved_script_path[VISUALIZER_PATH_CAPACITY];
  const char* script_path = state->view_name;
  if (state->view_name[0] != '/') {
    const size_t name_length = strlen(state->view_name);
    const int has_lua_suffix = name_length >= 4 &&
        strcmp(state->view_name + name_length - 4, ".lua") == 0;
    const int written = snprintf(resolved_script_path,
        sizeof(resolved_script_path), "%s/%s%s",
        PLAINROOT_AUDIO_VISUALIZER_VIEWS_DIR, state->view_name,
        has_lua_suffix ? "" : ".lua");
    if (written < 0 || (size_t)written >= sizeof(resolved_script_path))
      return 0;
    script_path = resolved_script_path;
  }
  if (!is_regular_file(script_path) && state->view_name[0] != '/' &&
      PLAINROOT_AUDIO_VISUALIZER_VIEWS_SOURCE_DIR[0] != '\0') {
    const size_t name_length = strlen(state->view_name);
    const int has_lua_suffix = name_length >= 4 &&
        strcmp(state->view_name + name_length - 4, ".lua") == 0;
    const int written = snprintf(resolved_script_path,
        sizeof(resolved_script_path), "%s/%s%s",
        PLAINROOT_AUDIO_VISUALIZER_VIEWS_SOURCE_DIR, state->view_name,
        has_lua_suffix ? "" : ".lua");
    if (written < 0 || (size_t)written >= sizeof(resolved_script_path))
      return 0;
    script_path = resolved_script_path;
  }
  if (!is_regular_file(script_path)) return 0;
  char error[512] = {0};
  if (plainroot_canvas_lua_view_load_v1(state->lua_view, script_path, error,
                                      sizeof(error)) !=
          PLAINROOT_CANVAS_LUA_RESULT_OK ||
      plainroot_canvas_lua_view_get_bar_count_v1(
          state->lua_view, &state->requested_bar_count) !=
          PLAINROOT_CANVAS_LUA_RESULT_OK)
    return 0;
  state->waveform_only = strcmp(state->view_name, "wave") == 0 ||
                         strcmp(state->view_name, "wave_line") == 0;
  plainroot_audio_visualizer_options_v1 visualizer_options = {0};
  if (plainroot_audio_visualizer_options_default_v1(&visualizer_options) !=
      PLAINROOT_AUDIO_VISUALIZER_RESULT_OK)
    return 0;
  if (state->requested_bar_count > 0 &&
      state->bar_count > state->requested_bar_count)
    state->bar_count = state->requested_bar_count;
  visualizer_options.bar_count = state->bar_count;
  if (plainroot_audio_visualizer_set_options_v1(state->audio_visualizer,
                                               &visualizer_options) !=
      PLAINROOT_AUDIO_VISUALIZER_RESULT_OK)
    return 0;
  return 1;
}

static void* create_view(void* plugin_instance,
                         const plainroot_plugin_view_context_v1* context) {
  struct visualizer_state* state = plugin_instance;
  if (state == NULL || context == NULL || context->host == NULL ||
      context->host->output_count == NULL || context->host->get_output == NULL ||
      context->host->create_surface == NULL)
    return NULL;
  struct visualizer_view* view = calloc(1, sizeof(*view));
  if (view == NULL) return NULL;
  view->host = context->host;
  plainroot_plugin_output_v1 output = {sizeof(output), 0, NULL, 0, 0, 0};
  int found = 0;
  for (uint32_t i = 0; i < context->host->output_count(context->host); ++i) {
    if (!context->host->get_output(context->host, i, &output)) {
      free(view);
      return NULL;
    }
    if (state->output_name[0] == '\0' ||
        (output.name != NULL && strcmp(output.name, state->output_name) == 0)) {
      found = 1;
      break;
    }
  }
  if (!found) return view;
  plainroot_plugin_surface_v1 surface = {sizeof(surface), NULL};
  if (!context->host->create_surface(context->host, context->plugin_id,
                                     context->view_id, output.global_name,
                                     context->surface_options, &surface)) {
    free(view);
    return NULL;
  }
  view->output_global = output.global_name;
  view->output_width = output.width;
  view->output_height = output.height;
  view->surface_handle = surface.handle;
  return view;
}

static void destroy_view(void* plugin_instance, void* view_instance) {
  (void)plugin_instance;
  struct visualizer_view* view = view_instance;
  if (view != NULL && view->host != NULL && view->surface_handle != NULL &&
      view->host->destroy_surface != NULL) {
    plainroot_plugin_surface_v1 surface = {sizeof(surface), view->surface_handle};
    view->host->destroy_surface(view->host, &surface);
  }
  free(view);
}

static void update_view(void* plugin_instance, void* view_instance,
                        const plainroot_plugin_frame_v1* frame) {
  (void)plugin_instance;
  (void)view_instance;
  (void)frame;
}

int plainroot_sound_visualizer_render(void* instance, const plainroot_plugin_frame_v1* frame,
    const plainroot_plugin_host_v1* host, float origin_x, float origin_y,
    float area_width, float area_height, plainroot_render_command_list_v2* commands) {
  struct visualizer_state* state = instance;
  if (state == NULL || frame == NULL || state->audio_visualizer == NULL || commands == NULL) return 0;
  plainroot_canvas_lua_value_v1 bar_values[PLAINROOT_AUDIO_VISUALIZER_MAX_BARS];
  uint32_t bar_count = 0;
  if (!state->waveform_only) {
    double bars[PLAINROOT_AUDIO_VISUALIZER_MAX_BARS];
    const plainroot_audio_visualizer_frame_v1 audio_frame = {
        sizeof(plainroot_audio_visualizer_frame_v1), frame->spectrum,
        frame->spectrum_count, frame->spectrum_channels,
        frame->audio_level};
    if (plainroot_audio_visualizer_process_v1(
            state->audio_visualizer, &audio_frame, bars,
            PLAINROOT_AUDIO_VISUALIZER_MAX_BARS, &bar_count) !=
        PLAINROOT_AUDIO_VISUALIZER_RESULT_OK)
      return 0;
    for (uint32_t index = 0; index < bar_count; ++index) {
      bar_values[index] = (plainroot_canvas_lua_value_v1) {
          .struct_size = sizeof(bar_values[index]),
          .type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER,
          .number_value = fmin(1.0, fmax(0.0, bars[index] * state->gain)),
      };
    }
  }
  plainroot_canvas_lua_value_v1 waveform_values[PLAINROOT_AUDIO_WAVEFORM_FRAMES];
  const uint32_t waveform_count = frame->struct_size >=
          offsetof(plainroot_plugin_frame_v1, waveform_frames) +
              sizeof(frame->waveform_frames) &&
          frame->waveform != NULL
      ? (frame->waveform_frames < PLAINROOT_AUDIO_WAVEFORM_FRAMES
             ? frame->waveform_frames
             : PLAINROOT_AUDIO_WAVEFORM_FRAMES)
      : 0;
  for (uint32_t index = 0; index < waveform_count; ++index) {
    waveform_values[index] = (plainroot_canvas_lua_value_v1) {
        .struct_size = sizeof(waveform_values[index]),
        .type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER,
        .number_value = fminf(1.0F, fmaxf(-1.0F, frame->waveform[index] * state->gain)),
    };
  }
  plainroot_canvas_lua_value_v1 bars_field = {0};
  bars_field.struct_size = sizeof(bars_field);
  bars_field.type = PLAINROOT_CANVAS_LUA_VALUE_ARRAY;
  bars_field.name = "bars";
  bars_field.name_length = 4;
  bars_field.children = bar_values;
  bars_field.child_count = bar_count;
  plainroot_canvas_lua_value_v1 waveform_field = {0};
  waveform_field.struct_size = sizeof(waveform_field);
  waveform_field.type = PLAINROOT_CANVAS_LUA_VALUE_ARRAY;
  waveform_field.name = "waveform";
  waveform_field.name_length = 8;
  waveform_field.children = waveform_values;
  waveform_field.child_count = waveform_count;
  plainroot_canvas_lua_value_v1 data_fields[] = {
      bars_field, waveform_field,
      {.struct_size = sizeof(bars_field), .type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER,
       .name = "gap", .name_length = sizeof("gap") - 1, .number_value = state->gap},
      {.struct_size = sizeof(bars_field), .type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER,
       .name = "corner_radius", .name_length = sizeof("corner_radius") - 1, .number_value = state->corner_radius},
      {.struct_size = sizeof(bars_field), .type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER,
       .name = "stroke_width", .name_length = sizeof("stroke_width") - 1, .number_value = state->stroke_width},
  };
  plainroot_canvas_lua_context_v1 lua_context = {0};
  lua_context.struct_size = sizeof(lua_context);
  lua_context.area.struct_size = sizeof(lua_context.area);
  lua_context.area.x = origin_x;
  lua_context.area.y = origin_y;
  lua_context.area.width = area_width;
  lua_context.area.height = area_height;
  lua_context.area.scale = 1.0F;
  lua_context.theme.struct_size = sizeof(lua_context.theme);
  set_visualizer_theme(&lua_context, state, host);
  for (size_t role = 0; role < PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT; ++role)
    lua_context.theme.colors[role][3] *= state->opacity;
  lua_context.data = data_fields;
  lua_context.data_count = sizeof(data_fields) / sizeof(data_fields[0]);
  if (state->stroke_width == 0.0F) --lua_context.data_count;
  char error[512] = {0};
  return plainroot_canvas_lua_view_render_v1(state->lua_view, &lua_context, commands, error, sizeof(error)) ==
      PLAINROOT_CANVAS_LUA_RESULT_OK;
}

void* plainroot_sound_visualizer_create(const plainroot_plugin_setting_v1* settings, uint32_t count) {
  void* instance = create_instance(NULL);
  if (instance && !configure_instance(instance, settings, count)) {
    destroy_instance(instance);
    return NULL;
  }
  return instance;
}

void plainroot_sound_visualizer_destroy(void* instance) {
  destroy_instance(instance);
}

static int render_view(void* plugin_instance, void* view_instance,
                       const plainroot_plugin_render_context_v1* context) {
  struct visualizer_state* state = plugin_instance;
  struct visualizer_view* view = view_instance;
  if (view != NULL && view->surface_handle == NULL) return 1;
  if (state == NULL || view == NULL || context == NULL || context->frame == NULL ||
      context->emit == NULL || state->audio_visualizer == NULL)
    return 1;
  float area_width = state->width;
  float area_height = state->height;
  if (view->output_width > 0)
    area_width = fminf(area_width, (float)view->output_width);
  if (view->output_height > 0)
    area_height = fminf(area_height, (float)view->output_height);
  const float origin_x = state->centered
      ? fmaxf(0.0F, ((float)view->output_width - area_width) * 0.5F)
      : state->x;
  const float origin_y = state->centered
      ? fmaxf(0.0F, ((float)view->output_height - area_height) * 0.5F)
      : state->y;
  if (view->output_width > 0) {
    if (origin_x >= (float)view->output_width) return 1;
    area_width = fminf(area_width, (float)view->output_width - origin_x);
  }
  if (view->output_height > 0) {
    if (origin_y >= (float)view->output_height) return 1;
    area_height = fminf(area_height, (float)view->output_height - origin_y);
  }
  if (area_width <= 0.0F || area_height <= 0.0F) return 1;
  plainroot_render_command_list_v2* commands = plainroot_render_command_list_v2_create();
  if (commands == NULL) return 1;
  int success = plainroot_sound_visualizer_render(state, context->frame, view->host,
      origin_x, origin_y, area_width, area_height, commands);
  for (size_t index = 0; success &&
       index < plainroot_render_command_list_v2_count(commands); ++index) {
    plainroot_render_command_v2 source = {0};
    source.struct_size = sizeof(source);
    if (!plainroot_render_command_list_v2_get(commands, index, &source) ||
        (source.base.type != PLAINROOT_RENDER_COMMAND_RECTANGLE &&
         source.base.type != PLAINROOT_RENDER_COMMAND_ELLIPSE &&
         source.base.type != PLAINROOT_RENDER_COMMAND_POLYLINE)) {
      success = 0;
      break;
    }
    plainroot_plugin_render_command_v1 translated = {0};
    translated.struct_size = sizeof(translated);
    translated.type = source.base.type == PLAINROOT_RENDER_COMMAND_ELLIPSE
        ? PLAINROOT_PLUGIN_RENDER_ELLIPSE
        : source.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE
            ? PLAINROOT_PLUGIN_RENDER_POLYLINE
            : PLAINROOT_PLUGIN_RENDER_RECTANGLE;
    translated.output_global = view->output_global;
    translated.surface_handle = view->surface_handle;
    memcpy(translated.color, source.base.color, sizeof(translated.color));
    translated.x = source.base.x;
    translated.y = source.base.y;
    translated.width = source.base.width;
    translated.height = source.base.height;
    translated.corner_radius = source.base.corner_radius;
    translated.clip_enabled = source.base.has_clip;
    translated.clip_x = source.base.clip_x;
    translated.clip_y = source.base.clip_y;
    translated.clip_width = source.base.clip_width;
    translated.clip_height = source.base.clip_height;
    translated.bar_count = source.base.bar_count;
    translated.corner_radius = source.base.corner_radius;
    translated.spectrum = source.base.spectrum;
    translated.spectrum_count = source.base.spectrum_count;
    success = context->emit(context, &translated);
  }
  plainroot_render_command_list_v2_destroy(commands);
  return success;
}

static const plainroot_plugin_surface_options_v1 view_options = {
    sizeof(plainroot_plugin_surface_options_v1), PLAINROOT_PLUGIN_LAYER_BOTTOM,
    PLAINROOT_PLUGIN_ANCHOR_TOP | PLAINROOT_PLUGIN_ANCHOR_RIGHT |
        PLAINROOT_PLUGIN_ANCHOR_BOTTOM | PLAINROOT_PLUGIN_ANCHOR_LEFT,
    -1, 0, 0, 0};

static const plainroot_plugin_view_v1 views[] = {
    {sizeof(plainroot_plugin_view_v1), "bars",
     PLAINROOT_PLUGIN_VIEW_REQUIRES_AUDIO, view_options, create_view,
     destroy_view, update_view, render_view},
};

static const plainroot_plugin_descriptor_v1 descriptor = {
    PLAINROOT_PLUGIN_ABI_VERSION, sizeof(plainroot_plugin_descriptor_v1),
    "sound-visualizer", "PlainrootDE sound visualizer", 1, views, create_instance,
    configure_instance, destroy_instance};

const plainroot_plugin_descriptor_v1* plainroot_plugin_query_v1(void) {
  return &descriptor;
}
