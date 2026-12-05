#pragma once

#include "plugin_api.h"

#include <plainroot/render/render.h>

#ifdef __cplusplus
extern "C" {
#endif

void* plainroot_sound_visualizer_create(const plainroot_plugin_setting_v1* settings, uint32_t count);
void plainroot_sound_visualizer_destroy(void* instance);
int plainroot_sound_visualizer_render(void* instance, const plainroot_plugin_frame_v1* frame,
    const plainroot_plugin_host_v1* host, float x, float y, float width, float height,
    plainroot_render_command_list_v2* commands);

#ifdef __cplusplus
}
#endif
