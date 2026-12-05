#include "widget_texture.hpp"
#include <plainroot/image/image.h>
#include <cstdio>
#include <memory>

namespace plainroot::plugins::desktop {
bool upload_widget_texture(plainroot_toolkit_window* window, const std::filesystem::path& path,
                           plainroot_render_image_id& id, uint32_t width, uint32_t height, double* aspect) {
  plainroot_image_decode_options_v1 options{sizeof(options), width, height};
  plainroot_image* image = nullptr;
  char error[256]{};
  if (plainroot_image_load_file_with_options_v1(path.c_str(), &options, &image, error, sizeof(error)) ==
      PLAINROOT_IMAGE_RESULT_OK) {
    std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> owner(image, plainroot_image_destroy);
    plainroot_image_data_v1 data{};
    data.struct_size = sizeof(data);
    if (plainroot_image_get_data_v1(image, &data) == PLAINROOT_IMAGE_RESULT_OK) {
      plainroot_toolkit_image_data_v1 pixels{sizeof(pixels), data.width, data.height, data.row_stride,
                                             data.rgba, data.byte_count};
      const auto result = id ? plainroot_toolkit_window_update_image_v1(window, id, &pixels, error, sizeof(error))
          : plainroot_toolkit_window_create_image_v1(window, &pixels, &id, error, sizeof(error));
      if (result == PLAINROOT_TOOLKIT_RESULT_OK) {
        if (aspect) *aspect = static_cast<double>(data.width) / data.height;
        return true;
      }
    }
  }
  std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", path.c_str(), error);
  return false;
}
}
