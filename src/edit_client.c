#include <plainroot/plugins/client.h>
#include <systemd/sd-bus.h>

#include "edit_protocol.h"

#include <errno.h>
#include <stddef.h>
#include <stdarg.h>

static plainroot_plugins_edit_result_v1 call(const char *method, sd_bus_message **reply,
                                            const char *signature, ...) {
  sd_bus *bus = NULL;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (sd_bus_open_user(&bus) < 0) return PLAINROOT_PLUGINS_EDIT_UNAVAILABLE;
  sd_bus_set_method_call_timeout(bus, 5000000);
  va_list args;
  va_start(args, signature);
  int result = sd_bus_call_methodv(bus, PLAINROOT_PLUGINS_BUS_NAME,
      PLAINROOT_PLUGINS_BUS_PATH, PLAINROOT_PLUGINS_BUS_INTERFACE,
      method, &error, reply, signature, args);
  va_end(args);
  plainroot_plugins_edit_result_v1 status = PLAINROOT_PLUGINS_EDIT_FAILED;
  if (result >= 0) status = PLAINROOT_PLUGINS_EDIT_OK;
  else if (sd_bus_error_has_name(&error, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
           sd_bus_error_has_name(&error, SD_BUS_ERROR_NAME_HAS_NO_OWNER) || result == -ENOTCONN)
    status = PLAINROOT_PLUGINS_EDIT_UNAVAILABLE;
  sd_bus_error_free(&error);
  sd_bus_unref(bus);
  return status;
}

static plainroot_plugins_edit_result_v1 get(const char *method, const char *signature, void *value) {
  sd_bus_message *reply = NULL;
  plainroot_plugins_edit_result_v1 status = call(method, &reply, "");
  if (status == PLAINROOT_PLUGINS_EDIT_OK && sd_bus_message_read(reply, signature, value) <= 0)
    status = PLAINROOT_PLUGINS_EDIT_FAILED;
  sd_bus_message_unref(reply);
  return status;
}

plainroot_plugins_edit_result_v1 plainroot_plugins_set_edit_mode_v1(int enabled) {
  return call(PLAINROOT_PLUGINS_SET_EDIT_MODE, NULL, "b", enabled != 0);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_get_edit_mode_v1(int *enabled) {
  if (!enabled) return PLAINROOT_PLUGINS_EDIT_FAILED;
  *enabled = 0;
  return get(PLAINROOT_PLUGINS_GET_EDIT_MODE, "b", enabled);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_set_widgets_enabled_v1(int enabled) {
  return call(PLAINROOT_PLUGINS_SET_WIDGETS_ENABLED, NULL, "b", enabled != 0);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_get_widgets_enabled_v1(int *enabled) {
  if (!enabled) return PLAINROOT_PLUGINS_EDIT_FAILED;
  *enabled = 0;
  return get(PLAINROOT_PLUGINS_GET_WIDGETS_ENABLED, "b", enabled);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_get_widget_types_v1(uint32_t *types) {
  if (!types) return PLAINROOT_PLUGINS_EDIT_FAILED;
  *types = 0;
  return get(PLAINROOT_PLUGINS_GET_WIDGET_TYPES, "u", types);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_add_widget_v1(
    plainroot_plugins_widget_v1 type, const char *output) {
  if (!output || !*output) return PLAINROOT_PLUGINS_EDIT_FAILED;
  return call(PLAINROOT_PLUGINS_ADD_WIDGET, NULL, "us", (uint32_t)type, output);
}
