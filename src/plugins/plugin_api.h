#ifndef PLAINROOT_PLUGIN_API_H
#define PLAINROOT_PLUGIN_API_H

#include <stddef.h>
#include <stdint.h>

#define PLAINROOT_PLUGIN_ABI_VERSION 1u
#define PLAINROOT_PLUGIN_CANVAS_THEME_COLOR_COUNT 9u

enum {
  PLAINROOT_PLUGIN_CANVAS_THEME_CANVAS = 0,
  PLAINROOT_PLUGIN_CANVAS_THEME_SURFACE = 1,
  PLAINROOT_PLUGIN_CANVAS_THEME_SURFACE_VARIANT = 2,
  PLAINROOT_PLUGIN_CANVAS_THEME_TEXT_PRIMARY = 3,
  PLAINROOT_PLUGIN_CANVAS_THEME_TEXT_SECONDARY = 4,
  PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT = 5,
  PLAINROOT_PLUGIN_CANVAS_THEME_ON_ACCENT = 6,
  PLAINROOT_PLUGIN_CANVAS_THEME_FOCUS = 7,
  PLAINROOT_PLUGIN_CANVAS_THEME_DANGER = 8,
};

typedef struct plainroot_plugin_host_v1 plainroot_plugin_host_v1;
typedef struct plainroot_plugin_view_context_v1 plainroot_plugin_view_context_v1;

typedef struct plainroot_plugin_setting_v1 {
  uint32_t struct_size;
  const char* key;
  const char* value;
} plainroot_plugin_setting_v1;

typedef struct plainroot_plugin_output_v1 {
  uint32_t struct_size;
  uint32_t global_name;
  const char* name;
  uint32_t width;
  uint32_t height;
  int32_t scale;
} plainroot_plugin_output_v1;

typedef struct plainroot_plugin_surface_v1 {
  uint32_t struct_size;
  void* handle;
} plainroot_plugin_surface_v1;

enum {
  PLAINROOT_PLUGIN_LAYER_BACKGROUND = 0,
  PLAINROOT_PLUGIN_LAYER_BOTTOM = 1,
  PLAINROOT_PLUGIN_LAYER_TOP = 2,
  PLAINROOT_PLUGIN_LAYER_OVERLAY = 3,
};

enum {
  /* The host must provide live waveform and spectrum snapshots to this view. */
  PLAINROOT_PLUGIN_VIEW_REQUIRES_AUDIO = 1u << 0,
};

enum {
  PLAINROOT_PLUGIN_ANCHOR_TOP = 1u << 0,
  PLAINROOT_PLUGIN_ANCHOR_RIGHT = 1u << 1,
  PLAINROOT_PLUGIN_ANCHOR_BOTTOM = 1u << 2,
  PLAINROOT_PLUGIN_ANCHOR_LEFT = 1u << 3,
};

typedef struct plainroot_plugin_surface_options_v1 {
  uint32_t struct_size;
  uint32_t layer;
  uint32_t anchors;
  int32_t exclusive_zone;
  uint32_t keyboard_interactivity;
  uint32_t width;
  uint32_t height;
} plainroot_plugin_surface_options_v1;

typedef struct plainroot_plugin_frame_v1 {
  uint32_t struct_size;
  uint64_t timestamp_ns;
  double audio_level;
  const double* spectrum;
  uint32_t spectrum_count;
  uint32_t spectrum_channels;
  const float* waveform;
  uint32_t waveform_frames;
} plainroot_plugin_frame_v1;

typedef struct plainroot_plugin_canvas_theme_v1 {
  uint32_t struct_size;
  uint32_t flags;
  /* Stable order: canvas, surface, surface_variant, text_primary,
   * text_secondary, accent, on_accent, focus, danger. */
  float colors[PLAINROOT_PLUGIN_CANVAS_THEME_COLOR_COUNT][4];
} plainroot_plugin_canvas_theme_v1;

enum {
  PLAINROOT_PLUGIN_CANVAS_THEME_DARK = 1u << 0,
  PLAINROOT_PLUGIN_CANVAS_THEME_HIGH_CONTRAST = 1u << 1,
};

enum {
  PLAINROOT_PLUGIN_RENDER_CLEAR_COLOR = 1u,
  PLAINROOT_PLUGIN_RENDER_RECTANGLE = 2u,
  PLAINROOT_PLUGIN_RENDER_TEXT = 3u,
  PLAINROOT_PLUGIN_RENDER_SPECTRUM_BARS = 4u,
  PLAINROOT_PLUGIN_RENDER_ELLIPSE = 5u,
  /* Geometry is x/y/width/height bounds, corner_radius is stroke width,
   * bar_count is point count, and spectrum stores [x,y,r,g,b,a] tuples. */
  PLAINROOT_PLUGIN_RENDER_POLYLINE = 6u,
};

typedef struct plainroot_plugin_render_command_v1 {
  uint32_t struct_size;
  uint32_t type;
  uint32_t output_global;
  void* surface_handle;
  float color[4];
  float x;
  /* Text uses output pixel coordinates with y on the glyph baseline. */
  float y;
  float width;
  float height;
  const char* text;
  float font_size;
  /* Optional pixel-space clip rectangle for rectangle and text commands. */
  uint32_t clip_enabled;
  float clip_x;
  float clip_y;
  float clip_width;
  float clip_height;
  uint32_t bar_count;
  uint32_t bar_channel;
  float bar_gap;
  float corner_radius;
  const double* spectrum;
  uint32_t spectrum_count;
} plainroot_plugin_render_command_v1;

typedef struct plainroot_plugin_render_context_v1 {
  uint32_t struct_size;
  const plainroot_plugin_host_v1* host;
  const plainroot_plugin_frame_v1* frame;
  void* surface_handle;
  uint32_t output_global;
  void* user_data;
  int (*emit)(const struct plainroot_plugin_render_context_v1* context,
              const plainroot_plugin_render_command_v1* command);
} plainroot_plugin_render_context_v1;

typedef void (*plainroot_plugin_log_fn)(const plainroot_plugin_host_v1* host,
                                      uint32_t level, const char* message);
typedef int (*plainroot_plugin_create_surface_fn)(
    const plainroot_plugin_host_v1* host, const char* plugin_id,
    const char* view_id, uint32_t output_global,
    const plainroot_plugin_surface_options_v1* options,
    plainroot_plugin_surface_v1* surface);
typedef void (*plainroot_plugin_destroy_surface_fn)(
    const plainroot_plugin_host_v1* host, plainroot_plugin_surface_v1* surface);
/* Optional append-only host capability. Plugins must check struct_size before
 * reading this callback. The returned theme is copied to the caller. */
typedef int (*plainroot_plugin_get_canvas_theme_fn)(
    const plainroot_plugin_host_v1* host,
    plainroot_plugin_canvas_theme_v1* theme);

struct plainroot_plugin_host_v1 {
  uint32_t abi_version;
  uint32_t struct_size;
  void* user_data;
  plainroot_plugin_log_fn log;
  uint32_t (*output_count)(const plainroot_plugin_host_v1* host);
  int (*get_output)(const plainroot_plugin_host_v1* host, uint32_t index,
                    plainroot_plugin_output_v1* output);
  plainroot_plugin_create_surface_fn create_surface;
  plainroot_plugin_destroy_surface_fn destroy_surface;
  plainroot_plugin_get_canvas_theme_fn get_canvas_theme;
};

typedef void* (*plainroot_plugin_view_create_fn)(void* plugin_instance,
                                               const struct plainroot_plugin_view_context_v1* context);
typedef void (*plainroot_plugin_view_destroy_fn)(void* plugin_instance,
                                               void* view_instance);
typedef void (*plainroot_plugin_view_update_fn)(
    void* plugin_instance, void* view_instance,
    const plainroot_plugin_frame_v1* frame);
typedef int (*plainroot_plugin_view_render_fn)(
    void* plugin_instance, void* view_instance,
    const plainroot_plugin_render_context_v1* context);
typedef int (*plainroot_plugin_configure_fn)(
    void* plugin_instance, const plainroot_plugin_setting_v1* settings,
    uint32_t setting_count);
struct plainroot_plugin_view_context_v1 {
  uint32_t struct_size;
  const plainroot_plugin_host_v1* host;
  const char* plugin_id;
  const char* view_id;
  const plainroot_plugin_surface_options_v1* surface_options;
};

typedef struct plainroot_plugin_view_v1 {
  uint32_t struct_size;
  const char* id;
  uint32_t capabilities;
  plainroot_plugin_surface_options_v1 surface_options;
  plainroot_plugin_view_create_fn create;
  plainroot_plugin_view_destroy_fn destroy;
  plainroot_plugin_view_update_fn update;
  plainroot_plugin_view_render_fn render;
} plainroot_plugin_view_v1;

typedef struct plainroot_plugin_descriptor_v1 {
  uint32_t abi_version;
  uint32_t struct_size;
  const char* id;
  const char* name;
  uint32_t view_count;
  const plainroot_plugin_view_v1* views;
  void* (*create)(const plainroot_plugin_host_v1* host);
  plainroot_plugin_configure_fn configure;
  void (*destroy)(void* instance);
} plainroot_plugin_descriptor_v1;

typedef const plainroot_plugin_descriptor_v1* (*plainroot_plugin_query_v1_fn)(void);

#endif
