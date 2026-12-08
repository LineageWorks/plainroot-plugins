/**
 * @file
 * @brief Widget-host client operations for installed plugins, placement, and edit sessions.
 */

#ifndef PLAINROOT_PLUGINS_CLIENT_H
#define PLAINROOT_PLUGINS_CLIENT_H

#include <stdint.h>

#if defined(__GNUC__)
#define PLAINROOT_PLUGINS_API __attribute__((visibility("default")))
#else
#define PLAINROOT_PLUGINS_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Session-local Hyprland edit workspaces use this reserved name prefix. */
#define PLAINROOT_PLUGINS_EDIT_WORKSPACE_PREFIX "plainroot-widget-edit-"

typedef enum {
  PLAINROOT_PLUGINS_EDIT_OK = 0,
  PLAINROOT_PLUGINS_EDIT_UNAVAILABLE = 1,
  PLAINROOT_PLUGINS_EDIT_FAILED = 2,
} plainroot_plugins_edit_result_v1;

/** Nonzero enables editing. Both calls use the current session bus and
 * return UNAVAILABLE if the desktop widget host is absent. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_set_edit_mode_v1(int enabled);

PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_get_edit_mode_v1(int *enabled);

/** Toggle all configured widgets in the running session. Layout and settings
 * persist. Disabling widgets also exits edit mode. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_set_widgets_enabled_v1(int enabled);

PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_get_widgets_enabled_v1(int *enabled);

typedef enum {
  PLAINROOT_PLUGINS_WIDGET_CLOCK = 1u << 0,
  PLAINROOT_PLUGINS_WIDGET_WEATHER = 1u << 1,
  PLAINROOT_PLUGINS_WIDGET_VISUALIZER = 1u << 2,
  PLAINROOT_PLUGINS_WIDGET_PLAYER = 1u << 3,
} plainroot_plugins_widget_v1;

/** Returns the mask of desktop widget types available from this host. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_get_widget_types_v1(uint32_t *types);

/** Place a widget at the center of the named Wayland output and start editing.
 * If a singleton widget already exists, move it and keep its settings. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_add_widget_v1(plainroot_plugins_widget_v1 type, const char *output);

#ifdef __cplusplus
}
#endif
#endif
