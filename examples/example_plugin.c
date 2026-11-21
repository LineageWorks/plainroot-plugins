#include "../src/plugins/plugin_api.h"

#include <string.h>
#include <stdlib.h>

static void* test_surface_handle = NULL;
static const plainroot_plugin_host_v1* test_host = NULL;
static uint32_t test_output_global = 0;
static char test_output_name[128] = "";
static char test_text[256] = "PlainrootDE";

static void* create_instance(const plainroot_plugin_host_v1* host) {
  (void)host;
  return malloc(1);
}

static void destroy_instance(void* instance) {
  free(instance);
}

static int configure_instance(void* instance,
                              const plainroot_plugin_setting_v1* settings,
                              uint32_t setting_count) {
  (void)instance;
  for (uint32_t index = 0; index < setting_count; ++index) {
    if (settings[index].key == NULL || settings[index].value == NULL)
      return 0;
    if (strcmp(settings[index].key, "text") == 0) {
      strncpy(test_text, settings[index].value, sizeof(test_text) - 1);
      test_text[sizeof(test_text) - 1] = '\0';
    } else if (strcmp(settings[index].key, "output") == 0) {
      strncpy(test_output_name, settings[index].value,
              sizeof(test_output_name) - 1);
      test_output_name[sizeof(test_output_name) - 1] = '\0';
    }
  }
  return 1;
}

static void* create_view(void* plugin_instance,
                         const plainroot_plugin_view_context_v1* context) {
  (void)plugin_instance;
  test_host = context != NULL ? context->host : NULL;
  if (context == NULL || context->host == NULL ||
      context->host->output_count == NULL ||
      context->host->output_count(context->host) == 0)
    return NULL;
  if (context->host->create_surface != NULL) {
    plainroot_plugin_output_v1 output = {sizeof(plainroot_plugin_output_v1), 0,
                                       NULL, 0, 0, 0};
    int found = 0;
    for (uint32_t index = 0; index < context->host->output_count(context->host);
         ++index) {
      if (context->host->get_output == NULL ||
          !context->host->get_output(context->host, index, &output))
        return NULL;
      if (output.name != NULL && strcmp(output.name, test_output_name) == 0) {
        found = 1;
        break;
      }
    }
    if (!found) {
      if (context->host->get_output == NULL ||
          !context->host->get_output(context->host, 0, &output))
        return NULL;
    }
    test_output_global = output.global_name;
    plainroot_plugin_surface_v1 surface = {sizeof(plainroot_plugin_surface_v1), NULL};
    if (!context->host->create_surface(
            context->host, context->plugin_id, context->view_id,
            output.global_name,
            context->surface_options, &surface))
      return NULL;
    test_surface_handle = surface.handle;
  }
  return malloc(1);
}

static void destroy_view(void* plugin_instance, void* view_instance) {
  (void)plugin_instance;
  if (test_surface_handle != NULL && test_host != NULL &&
      test_host->destroy_surface != NULL) {
    plainroot_plugin_surface_v1 surface = {sizeof(plainroot_plugin_surface_v1),
                                         test_surface_handle};
    test_host->destroy_surface(test_host, &surface);
    test_surface_handle = NULL;
  }
  test_host = NULL;
  free(view_instance);
}

static void update_view(void* plugin_instance, void* view_instance,
                        const plainroot_plugin_frame_v1* frame) {
  (void)plugin_instance;
  (void)view_instance;
  (void)frame;
}

static int render_view(void* plugin_instance, void* view_instance,
                       const plainroot_plugin_render_context_v1* context) {
  (void)plugin_instance;
  (void)view_instance;
  if (context == NULL || context->frame == NULL || context->emit == NULL)
    return 0;
  plainroot_plugin_render_command_v1 text = {0};
  text.struct_size = sizeof(text);
  text.type = PLAINROOT_PLUGIN_RENDER_TEXT;
  text.surface_handle = test_surface_handle;
  text.color[0] = 1.0F;
  text.color[1] = 1.0F;
  text.color[2] = 1.0F;
  text.color[3] = 1.0F;
  text.x = 18.0F;
  text.y = 24.0F;
  text.text = test_text;
  text.font_size = 24.0F;
  return context->emit(context, &text);
}

static const plainroot_plugin_surface_options_v1 view_options = {
    sizeof(plainroot_plugin_surface_options_v1), PLAINROOT_PLUGIN_LAYER_BACKGROUND,
    PLAINROOT_PLUGIN_ANCHOR_TOP | PLAINROOT_PLUGIN_ANCHOR_LEFT, 0, 0, 480, 80};

static const plainroot_plugin_view_v1 views[] = {
    {sizeof(plainroot_plugin_view_v1), "test-view", 0, view_options, create_view,
     destroy_view, update_view, render_view},
};

static const plainroot_plugin_descriptor_v1 descriptor = {
    PLAINROOT_PLUGIN_ABI_VERSION,
    sizeof(plainroot_plugin_descriptor_v1),
    "test-plugin",
    "PlainrootDE test plugin",
    1,
    views,
    create_instance,
    configure_instance,
    destroy_instance,
};

const plainroot_plugin_descriptor_v1* plainroot_plugin_query_v1(void) {
  return &descriptor;
}
