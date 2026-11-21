#include <plainroot/plugins/client.h>
#include <systemd/sd-bus.h>

#include "edit_protocol.h"

#include <errno.h>
#include <stddef.h>

static plainroot_plugins_edit_result_v1 call_switch(const char *method, int *enabled, int set) {
  if (!enabled) return PLAINROOT_PLUGINS_EDIT_FAILED;
  if (!set) *enabled = 0;
  sd_bus *bus = NULL;
  sd_bus_message *reply = NULL;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (sd_bus_open_user(&bus) < 0) return PLAINROOT_PLUGINS_EDIT_UNAVAILABLE;
  sd_bus_set_method_call_timeout(bus, 5000000);
  int result = sd_bus_call_method(bus, PLAINROOT_PLUGINS_BUS_NAME,
      PLAINROOT_PLUGINS_BUS_PATH, PLAINROOT_PLUGINS_BUS_INTERFACE,
      method,
      &error, &reply, set ? "b" : "", set && *enabled);
  plainroot_plugins_edit_result_v1 status = PLAINROOT_PLUGINS_EDIT_FAILED;
  if (result >= 0 && (set || sd_bus_message_read(reply, "b", enabled) > 0))
    status = PLAINROOT_PLUGINS_EDIT_OK;
  else if (sd_bus_error_has_name(&error, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
           sd_bus_error_has_name(&error, SD_BUS_ERROR_NAME_HAS_NO_OWNER) || result == -ENOTCONN)
    status = PLAINROOT_PLUGINS_EDIT_UNAVAILABLE;
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  sd_bus_unref(bus);
  return status;
}

plainroot_plugins_edit_result_v1 plainroot_plugins_set_edit_mode_v1(int enabled) {
  return call_switch(PLAINROOT_PLUGINS_SET_EDIT_MODE, &enabled, 1);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_get_edit_mode_v1(int *enabled) {
  return call_switch(PLAINROOT_PLUGINS_GET_EDIT_MODE, enabled, 0);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_set_widgets_enabled_v1(int enabled) {
  return call_switch(PLAINROOT_PLUGINS_SET_WIDGETS_ENABLED, &enabled, 1);
}

plainroot_plugins_edit_result_v1 plainroot_plugins_get_widgets_enabled_v1(int *enabled) {
  return call_switch(PLAINROOT_PLUGINS_GET_WIDGETS_ENABLED, enabled, 0);
}
