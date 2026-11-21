#pragma once

#include "../wayland/overlay_surfaces.hpp"

#include <plainroot/gfx/vulkan.h>
#include <plainroot/render/render.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace plainroot::graphics {

class VulkanRenderer final {
 public:
  explicit VulkanRenderer(wayland::OverlaySurfaceManager& surfaces);
  VulkanRenderer(const VulkanRenderer&) = delete;
  VulkanRenderer& operator=(const VulkanRenderer&) = delete;
  ~VulkanRenderer();

  bool initialize(std::string* error);
  bool update_commands(const render::CommandListV2& commands,
                       std::string* error);
  bool needs_recreate() const;
  void shutdown();
  bool render_frame(std::string* error);
  bool render_frame(std::uint32_t* result_flags, std::string* error);

 private:
  static int target_count(void* user_data, size_t* count);
  static int get_target(void* user_data, size_t index,
                        plainroot_gfx_vulkan_target_v1* target);
  static int create_surface(void* user_data, VkInstance instance,
                            const plainroot_gfx_vulkan_target_v1* target,
                            VkSurfaceKHR* surface);

  wayland::OverlaySurfaceManager& surfaces_;
  std::vector<const char*> instance_extensions_;
  std::string create_error_;
  std::unique_ptr<plainroot_gfx_vulkan_renderer,
                  void (*)(plainroot_gfx_vulkan_renderer*)> renderer_;
};

}  // namespace plainroot::graphics
