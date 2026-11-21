#ifndef PLAINROOT_PLUGINS_CLIENT_H
#define PLAINROOT_PLUGINS_CLIENT_H

#if defined(__GNUC__)
#define PLAINROOT_PLUGINS_API __attribute__((visibility("default")))
#else
#define PLAINROOT_PLUGINS_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  PLAINROOT_PLUGINS_EDIT_OK = 0,
  PLAINROOT_PLUGINS_EDIT_UNAVAILABLE = 1,
  PLAINROOT_PLUGINS_EDIT_FAILED = 2,
} plainroot_plugins_edit_result_v1;

/* Nonzero enables editing. Both calls use the current session bus and
 * return UNAVAILABLE if the desktop widget host is absent. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_set_edit_mode_v1(int enabled);

PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_get_edit_mode_v1(int *enabled);

/* Toggle all configured widgets in the running session. Layout and settings
 * persist. Disabling widgets also exits edit mode. */
PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_set_widgets_enabled_v1(int enabled);

PLAINROOT_PLUGINS_API plainroot_plugins_edit_result_v1
plainroot_plugins_get_widgets_enabled_v1(int *enabled);

#ifdef __cplusplus
}
#endif
#endif
