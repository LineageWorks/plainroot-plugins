#include "vulkan_renderer.hpp"

#include <vulkan/vulkan_wayland.h>

#include <array>
#include <iterator>
#include <optional>

namespace plainroot::graphics {
namespace {

void write_error(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

}  // namespace

VulkanRenderer::VulkanRenderer(wayland::OverlaySurfaceManager& surfaces)
    : surfaces_(surfaces),
      renderer_(nullptr, plainroot_gfx_vulkan_renderer_destroy) {
  instance_extensions_ = {VK_KHR_SURFACE_EXTENSION_NAME,
                          VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};

  plainroot_gfx_vulkan_options_v1 options{};
  options.struct_size = sizeof(options);
  options.default_settings.struct_size = sizeof(options.default_settings);
  options.default_settings.clear_color[3] = 1.0F;
  options.default_settings.audio_gain = 1.0F;
  options.instance_extensions = instance_extensions_.data();
  options.instance_extension_count = instance_extensions_.size();

  plainroot_gfx_vulkan_surface_provider_v1 provider{};
  provider.struct_size = sizeof(provider);
  provider.user_data = this;
  provider.target_count = target_count;
  provider.get_target = get_target;
  provider.create_surface = create_surface;
  std::array<char, 512> error{};
  renderer_.reset(plainroot_gfx_vulkan_renderer_create(
      &options, &provider, error.data(), error.size()));
  create_error_ = error.data();
}

VulkanRenderer::~VulkanRenderer() { shutdown(); }

bool VulkanRenderer::initialize(std::string* error) {
  if (!renderer_) {
    write_error(error, create_error_.empty() ? "unable to create shared Vulkan renderer"
                                             : create_error_.c_str());
    return false;
  }
  std::array<char, 512> message{};
  if (plainroot_gfx_vulkan_renderer_initialize(renderer_.get(), message.data(),
                                              message.size()))
    return true;
  write_error(error, message.data());
  return false;
}

bool VulkanRenderer::update_commands(
    const render::CommandListV2& commands, std::string* error) {
  if (!renderer_) return false;
  size_t count = 0;
  if (!target_count(this, &count)) {
    write_error(error, "unable to enumerate Vulkan render targets");
    return false;
  }

  for (size_t index = 0; index < count; ++index) {
    plainroot_gfx_vulkan_target_v1 target{};
    target.struct_size = sizeof(target);
    if (!get_target(this, index, &target)) {
      write_error(error, "unable to read Vulkan render target");
      return false;
    }

    bool already_routed = count == 1;
    const auto command_count = commands.size();
    for (size_t command_index = 0; already_routed && command_index < command_count;
         ++command_index) {
      render::CommandV2 command{};
      if (!commands.get(command_index, &command)) {
        write_error(error, "unable to read render command");
        return false;
      }
      already_routed = command.base.user_tag == target.user_tag &&
          (command.base.target_id == 0 || command.base.target_id == target.target_id);
    }

    std::optional<render::CommandListV2> target_commands;
    if (!already_routed) {
      target_commands.emplace();
      if (!target_commands->valid()) {
        write_error(error, "unable to allocate target render commands");
        return false;
      }
      for (size_t command_index = 0; command_index < command_count; ++command_index) {
        render::CommandV2 command{};
        if (!commands.get(command_index, &command)) {
          write_error(error, "unable to read render command");
          return false;
        }
        if (command.base.user_tag != target.user_tag) continue;
        command.base.target_id = target.target_id;
        if (!target_commands->emit(command)) {
          write_error(error, "unable to copy render command for target");
          return false;
        }
      }
    }

    plainroot_gfx_vulkan_frame_v2 frame{};
    frame.struct_size = sizeof(frame);
    frame.target_id = target.target_id;
    frame.target_generation = target.generation;
    frame.user_tag = target.user_tag;
    frame.scale = 1.0F;
    frame.commands = already_routed ? commands.native_handle()
                                    : target_commands->native_handle();
    std::array<char, 512> message{};
    if (!plainroot_gfx_vulkan_renderer_submit_frame_v2(
            renderer_.get(), &frame, message.data(), message.size())) {
      write_error(error, message.data());
      return false;
    }
  }
  return true;
}

bool VulkanRenderer::needs_recreate() const {
  return renderer_ &&
         plainroot_gfx_vulkan_renderer_needs_recreate(renderer_.get()) != 0;
}

void VulkanRenderer::shutdown() {
  if (renderer_) plainroot_gfx_vulkan_renderer_shutdown(renderer_.get());
}

bool VulkanRenderer::render_frame(std::string* error) {
  return render_frame(nullptr, error);
}

bool VulkanRenderer::render_frame(std::uint32_t* result_flags,
                                  std::string* error) {
  if (!renderer_) return false;
  std::array<char, 512> message{};
  plainroot_gfx_vulkan_frame_result_v1 result{};
  result.struct_size = sizeof(result);
  if (plainroot_gfx_vulkan_renderer_render_frame_with_result_v1(
          renderer_.get(), &result, message.data(), message.size())) {
    if (result_flags != nullptr) *result_flags = result.flags;
    return true;
  }
  write_error(error, message.data());
  return false;
}

int VulkanRenderer::target_count(void* user_data, size_t* count) {
  if (user_data == nullptr || count == nullptr) return 0;
  const auto& surfaces = static_cast<VulkanRenderer*>(user_data)->surfaces_;
  *count = surfaces.plugin_surfaces().size();
  return 1;
}

int VulkanRenderer::get_target(void* user_data, size_t index,
                               plainroot_gfx_vulkan_target_v1* target) {
  if (target == nullptr || target->struct_size < sizeof(*target)) return 0;
  auto& surfaces = static_cast<VulkanRenderer*>(user_data)->surfaces_;
  if (index >= surfaces.plugin_surfaces().size()) return 0;
  auto item = surfaces.plugin_surfaces().begin();
  std::advance(item, static_cast<std::ptrdiff_t>(index));
  const auto& info = item->second;
  target->target_id = info.output_global_name;
  target->user_tag = info.handle;
  const auto output = surfaces.outputs().outputs().find(info.output_global_name);
  target->target_name = output == surfaces.outputs().outputs().end()
                            ? ""
                            : output->second.name.c_str();
  target->width = info.width;
  target->height = info.height;
  target->generation = surfaces.revision();
  target->flags = static_cast<std::uint32_t>(
                      PLAINROOT_GFX_VULKAN_TARGET_TRANSPARENT) |
                  (info.configured
                       ? static_cast<std::uint32_t>(
                             PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED)
                       : 0U) |
                  (info.closed
                       ? static_cast<std::uint32_t>(
                             PLAINROOT_GFX_VULKAN_TARGET_CLOSED)
                       : 0U);
  return 1;
}

int VulkanRenderer::create_surface(
    void* user_data, VkInstance instance,
    const plainroot_gfx_vulkan_target_v1* target, VkSurfaceKHR* surface) {
  if (target == nullptr || surface == nullptr) return 0;
  auto& manager = static_cast<VulkanRenderer*>(user_data)->surfaces_;
  const auto plugin = manager.plugin_surfaces().find(target->user_tag);
  if (plugin == manager.plugin_surfaces().end() ||
      plugin->second.surface == nullptr)
    return 0;
  VkWaylandSurfaceCreateInfoKHR create_info{};
  create_info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
  create_info.display = manager.outputs().display();
  create_info.surface = plugin->second.surface;
  return vkCreateWaylandSurfaceKHR(instance, &create_info, nullptr, surface) ==
                 VK_SUCCESS
             ? 1
             : 0;
}

}  // namespace plainroot::graphics
