#pragma once
#include <filesystem>
#include <plainroot/toolkit/toolkit.h>

namespace plainroot::plugins::desktop {
bool upload_widget_texture(plainroot_toolkit_window* window, const std::filesystem::path& path,
                           plainroot_render_image_id& id, uint32_t width = 0, uint32_t height = 0, double* aspect = nullptr);
}
