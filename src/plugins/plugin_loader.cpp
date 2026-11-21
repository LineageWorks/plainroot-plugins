#include "plugin_loader.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>

namespace plainroot::plugins {

namespace {

constexpr std::size_t descriptor_required_size =
    offsetof(plainroot_plugin_descriptor_v1, destroy) + sizeof(void*);
constexpr std::size_t view_required_size =
    offsetof(plainroot_plugin_view_v1, render) +
    sizeof(plainroot_plugin_view_render_fn);

bool nonempty(const char* value) {
  return value != nullptr && value[0] != '\0';
}

bool validate_descriptor(const plainroot_plugin_descriptor_v1* descriptor,
                         std::string* error) {
  if (descriptor == nullptr) {
    if (error != nullptr) *error = "plugin query returned a null descriptor";
    return false;
  }
  if (descriptor->abi_version != PLAINROOT_PLUGIN_ABI_VERSION) {
    if (error != nullptr) *error = "plugin ABI version is unsupported";
    return false;
  }
  if (descriptor->struct_size < descriptor_required_size) {
    if (error != nullptr) *error = "plugin descriptor is truncated";
    return false;
  }
  if (!nonempty(descriptor->id) || !nonempty(descriptor->name)) {
    if (error != nullptr) *error = "plugin descriptor requires id and name";
    return false;
  }
  if (descriptor->view_count != 0 && descriptor->views == nullptr) {
    if (error != nullptr) *error = "plugin views are missing";
    return false;
  }
  if (descriptor->create == nullptr || descriptor->destroy == nullptr) {
    if (error != nullptr) *error = "plugin create and destroy callbacks are required";
    return false;
  }
  for (uint32_t index = 0; index < descriptor->view_count; ++index) {
    const auto& view = descriptor->views[index];
    if (view.struct_size < view_required_size || !nonempty(view.id) ||
        view.create == nullptr || view.destroy == nullptr ||
        view.update == nullptr || view.render == nullptr ||
        view.surface_options.struct_size < sizeof(plainroot_plugin_surface_options_v1) ||
        view.surface_options.layer > PLAINROOT_PLUGIN_LAYER_OVERLAY ||
        view.surface_options.keyboard_interactivity > 2) {
      if (error != nullptr) *error = "plugin view descriptor is invalid";
      return false;
    }
    for (uint32_t previous = 0; previous < index; ++previous) {
      if (std::strcmp(view.id, descriptor->views[previous].id) == 0) {
        if (error != nullptr) *error = "plugin view IDs must be unique";
        return false;
      }
    }
  }
  return true;
}

int emit_render_command(const plainroot_plugin_render_context_v1* context,
                        const plainroot_plugin_render_command_v1* command) {
  constexpr std::size_t required_command_size =
      offsetof(plainroot_plugin_render_command_v1, font_size) + sizeof(float);
  constexpr std::size_t clip_command_size =
      offsetof(plainroot_plugin_render_command_v1, clip_height) + sizeof(float);
  constexpr std::size_t polyline_command_size =
      offsetof(plainroot_plugin_render_command_v1, spectrum_count) +
      sizeof(uint32_t);
  if (context == nullptr || command == nullptr || context->user_data == nullptr ||
      command->struct_size < required_command_size ||
      (command->type != PLAINROOT_PLUGIN_RENDER_CLEAR_COLOR &&
       command->type != PLAINROOT_PLUGIN_RENDER_RECTANGLE &&
       command->type != PLAINROOT_PLUGIN_RENDER_ELLIPSE &&
       command->type != PLAINROOT_PLUGIN_RENDER_TEXT &&
       command->type != PLAINROOT_PLUGIN_RENDER_SPECTRUM_BARS &&
       command->type != PLAINROOT_PLUGIN_RENDER_POLYLINE))
    return 0;
  plainroot_render_command_v2 translated{};
  translated.struct_size = sizeof(translated);
  translated.base.struct_size = sizeof(translated.base);
  translated.base.type = command->type == PLAINROOT_PLUGIN_RENDER_ELLIPSE
      ? static_cast<uint32_t>(PLAINROOT_RENDER_COMMAND_ELLIPSE)
      : command->type == PLAINROOT_PLUGIN_RENDER_POLYLINE
          ? static_cast<uint32_t>(PLAINROOT_RENDER_COMMAND_POLYLINE)
          : command->type;
  translated.base.target_id = command->output_global;
  translated.base.user_tag = command->surface_handle;
  std::copy(std::begin(command->color), std::end(command->color),
            std::begin(translated.base.color));
  translated.base.x = command->x;
  translated.base.y = command->y;
  translated.base.width = command->width;
  translated.base.height = command->height;
  translated.base.text = command->text;
  translated.base.font_size = command->font_size;
  if (command->struct_size >= clip_command_size && command->clip_enabled != 0) {
    translated.base.has_clip = true;
    translated.base.clip_x = command->clip_x;
    translated.base.clip_y = command->clip_y;
    translated.base.clip_width = command->clip_width;
    translated.base.clip_height = command->clip_height;
  }
  if (command->struct_size >= polyline_command_size &&
      command->spectrum != nullptr && command->bar_count > 0 &&
      command->spectrum_count > 0) {
    translated.base.bar_count = command->bar_count;
    translated.base.bar_channel = command->bar_channel;
    translated.base.bar_gap = command->bar_gap;
    translated.base.corner_radius = command->corner_radius;
    translated.base.spectrum = command->spectrum;
    translated.base.spectrum_count = command->spectrum_count;
  }
  auto* commands =
      static_cast<plainroot::render::CommandListV2*>(context->user_data);
  return commands->emit(translated) ? 1 : 0;
}

}  // namespace

PluginModule::PluginModule(void* handle, std::string path,
                           const plainroot_plugin_descriptor_v1* descriptor)
    : handle_(handle), path_(std::move(path)), descriptor_(descriptor) {}

PluginModule::PluginModule(PluginModule&& other) noexcept
    : handle_(other.handle_), path_(std::move(other.path_)),
      descriptor_(other.descriptor_) {
  other.handle_ = nullptr;
  other.descriptor_ = nullptr;
}

PluginModule& PluginModule::operator=(PluginModule&& other) noexcept {
  if (this == &other) return *this;
  close();
  handle_ = other.handle_;
  path_ = std::move(other.path_);
  descriptor_ = other.descriptor_;
  other.handle_ = nullptr;
  other.descriptor_ = nullptr;
  return *this;
}

PluginModule::~PluginModule() { close(); }

std::unique_ptr<PluginModule> PluginModule::from_builtin(
    const plainroot_plugin_descriptor_v1* descriptor, std::string* error) {
  if (!validate_descriptor(descriptor, error)) return nullptr;
  return std::unique_ptr<PluginModule>(
      new PluginModule(nullptr, "<built-in>", descriptor));
}

PluginInstance::PluginInstance(const PluginModule& module, void* instance)
    : module_(module), instance_(instance) {}

PluginInstance::~PluginInstance() {
  const auto& views = module_.descriptor().views;
  for (std::size_t index = views_.size(); index > 0; --index)
    views[index - 1].destroy(instance_, views_[index - 1]);
  module_.descriptor().destroy(instance_);
}

bool PluginInstance::configure(
    const std::map<std::string, std::string>& settings, std::string* error) {
  constexpr std::size_t max_setting_key_length = 256;
  constexpr std::size_t max_setting_value_length = 4096;
  for (const auto& [key, value] : settings) {
    if (key.empty() || key.size() > max_setting_key_length) {
      if (error != nullptr) *error = "plugin setting key must contain 1-256 characters";
      return false;
    }
    if (value.size() > max_setting_value_length) {
      if (error != nullptr)
        *error = "plugin setting '" + key + "' exceeds 4096 characters";
      return false;
    }
  }
  if (module_.descriptor().configure == nullptr) {
    if (!settings.empty() && error != nullptr)
      *error = "plugin does not accept configuration settings";
    return settings.empty();
  }
  std::vector<plainroot_plugin_setting_v1> values;
  values.reserve(settings.size());
  for (const auto& [key, value] : settings)
    values.push_back({sizeof(plainroot_plugin_setting_v1), key.c_str(), value.c_str()});
  if (module_.descriptor().configure(
          instance_, values.data(), static_cast<uint32_t>(values.size())) == 0) {
    if (error != nullptr)
      *error = "plugin '" + std::string(module_.descriptor().id) +
               "' rejected its configuration";
    return false;
  }
  return true;
}

bool PluginInstance::update(const plainroot_plugin_frame_v1& frame,
                            std::string* error) {
  const auto& descriptor = module_.descriptor();
  for (std::size_t index = 0; index < views_.size(); ++index) {
    const auto& view = descriptor.views[index];
    view.update(instance_, views_[index], &frame);
  }
  return true;
}

bool PluginInstance::render(const plainroot_plugin_frame_v1& frame,
                            render::CommandListV2* commands,
                            std::string* error) {
  if (commands == nullptr) {
    if (error != nullptr) *error = "plugin render command list is null";
    return false;
  }
  const auto& descriptor = module_.descriptor();
  for (std::size_t index = 0; index < views_.size(); ++index) {
    const plainroot_plugin_render_context_v1 context = {
        sizeof(plainroot_plugin_render_context_v1), host_, &frame, nullptr, 0,
        commands, emit_render_command};
    if (descriptor.views[index].render(instance_, views_[index], &context) == 0) {
      if (error != nullptr)
        *error = "plugin view render failed: " + std::string(descriptor.views[index].id);
      return false;
    }
  }
  return true;
}

bool PluginInstance::create_views(const plainroot_plugin_host_v1* host,
                                  std::string* error) {
  if (!views_.empty()) {
    if (error != nullptr) *error = "plugin views have already been created";
    return false;
  }
  const auto& descriptor = module_.descriptor();
  host_ = host;
  views_.reserve(descriptor.view_count);
  for (uint32_t index = 0; index < descriptor.view_count; ++index) {
    const plainroot_plugin_view_context_v1 context = {
        sizeof(plainroot_plugin_view_context_v1), host, descriptor.id,
        descriptor.views[index].id, &descriptor.views[index].surface_options};
    void* view = descriptor.views[index].create(instance_, &context);
    if (view == nullptr) {
      if (error != nullptr)
        *error = "plugin view creation failed: " +
                 std::string(descriptor.views[index].id);
      return false;
    }
    views_.push_back(view);
  }
  return true;
}

void PluginModule::close() {
  if (handle_ != nullptr) dlclose(handle_);
  handle_ = nullptr;
  descriptor_ = nullptr;
}

std::unique_ptr<PluginModule> PluginModule::load(const std::string& path,
                                                 std::string* error) {
  void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    if (error != nullptr) *error = dlerror();
    return nullptr;
  }
  dlerror();
  auto query = reinterpret_cast<plainroot_plugin_query_v1_fn>(
      dlsym(handle, "plainroot_plugin_query_v1"));
  const char* symbol_error = dlerror();
  if (symbol_error != nullptr || query == nullptr) {
    if (error != nullptr)
      *error = symbol_error != nullptr ? symbol_error : "plugin query symbol is missing";
    dlclose(handle);
    return nullptr;
  }
  const auto* descriptor = query();
  if (!validate_descriptor(descriptor, error)) {
    dlclose(handle);
    return nullptr;
  }
  return std::unique_ptr<PluginModule>(
      new PluginModule(handle, path, descriptor));
}

std::unique_ptr<PluginInstance> PluginModule::create(
    const plainroot_plugin_host_v1* host, std::string* error) const {
  void* instance = descriptor_->create(host);
  if (instance == nullptr && error != nullptr)
    *error = std::string("plugin instance creation failed for ") + descriptor_->id;
  if (instance == nullptr) return nullptr;
  return std::unique_ptr<PluginInstance>(new PluginInstance(*this, instance));
}

bool PluginRegistry::load(const std::string& path, std::string* error) {
  auto module = PluginModule::load(path, error);
  if (module == nullptr) return false;
  if (find(module->descriptor().id) != nullptr) {
    if (error != nullptr)
      *error = "duplicate plugin id: " + std::string(module->descriptor().id);
    return false;
  }
  modules_.push_back(std::move(module));
  return true;
}

bool PluginRegistry::load_builtin(
    const plainroot_plugin_descriptor_v1* descriptor, std::string* error) {
  auto module = PluginModule::from_builtin(descriptor, error);
  if (module == nullptr) return false;
  if (find(module->descriptor().id) != nullptr) {
    if (error != nullptr)
      *error = "duplicate plugin id: " + std::string(module->descriptor().id);
    return false;
  }
  modules_.push_back(std::move(module));
  return true;
}

const PluginModule* PluginRegistry::find(const std::string& id) const {
  for (const auto& module : modules_) {
    if (module->descriptor().id == id) return module.get();
  }
  return nullptr;
}

std::unique_ptr<PluginRuntime> PluginRuntime::prepare(
    const std::vector<PluginModuleSpec>& plugins,
    const plainroot_plugin_host_v1* host,
    std::string* error) {
  auto runtime = std::unique_ptr<PluginRuntime>(new PluginRuntime());
  for (const auto& plugin : plugins) {
    if (!runtime->registry_.load(plugin.path, error)) return nullptr;
  }
  runtime->instances_.reserve(runtime->registry_.modules().size());
  for (std::size_t index = 0; index < runtime->registry_.modules().size(); ++index) {
    const auto& module = runtime->registry_.modules()[index];
    runtime->settings_by_plugin_.emplace(module->descriptor().id,
                                         plugins[index].settings);
    auto instance = module->create(host, error);
    if (instance == nullptr) return nullptr;
    if (!instance->configure(plugins[index].settings, error)) return nullptr;
    if (!instance->create_views(host, error)) return nullptr;
    runtime->instances_.push_back(std::move(instance));
  }
  return runtime;
}

std::unique_ptr<PluginRuntime> PluginRuntime::prepare_builtin(
    const plainroot_plugin_descriptor_v1* descriptor,
    const std::map<std::string, std::string>& settings,
    const plainroot_plugin_host_v1* host, std::string* error) {
  auto runtime = std::unique_ptr<PluginRuntime>(new PluginRuntime());
  if (!runtime->registry_.load_builtin(descriptor, error)) return nullptr;
  const auto& module = runtime->registry_.modules().front();
  runtime->settings_by_plugin_.emplace(module->descriptor().id, settings);
  auto instance = module->create(host, error);
  if (instance == nullptr || !instance->configure(settings, error) ||
      !instance->create_views(host, error))
    return nullptr;
  runtime->instances_.push_back(std::move(instance));
  return runtime;
}

bool PluginRuntime::reconfigure_builtin(const std::map<std::string, std::string>& settings,
                                        std::string* error) {
  if (instances_.size() != 1 || settings_by_plugin_.size() != 1 ||
      !instances_.front()->configure(settings, error)) return false;
  settings_by_plugin_.begin()->second = settings;
  return true;
}

std::vector<std::string> PluginRuntime::plugin_ids() const {
  std::vector<std::string> result;
  result.reserve(registry_.modules().size());
  for (const auto& module : registry_.modules())
    result.emplace_back(module->descriptor().id);
  return result;
}

const std::map<std::string, std::string>* PluginRuntime::settings_for_plugin(
    const std::string& plugin_id) const {
  const auto found = settings_by_plugin_.find(plugin_id);
  return found == settings_by_plugin_.end() ? nullptr : &found->second;
}

bool PluginRuntime::requires_audio() const {
  for (const auto& module : registry_.modules()) {
    const auto& descriptor = module->descriptor();
    for (uint32_t index = 0; index < descriptor.view_count; ++index) {
      if ((descriptor.views[index].capabilities &
           PLAINROOT_PLUGIN_VIEW_REQUIRES_AUDIO) != 0)
        return true;
    }
  }
  return false;
}

bool PluginRuntime::update(const plainroot_plugin_frame_v1& frame,
                           std::string* error) {
  for (const auto& instance : instances_) {
    if (!instance->update(frame, error)) return false;
  }
  return true;
}

bool PluginRuntime::render(const plainroot_plugin_frame_v1& frame,
                           render::CommandListV2* commands,
                           std::string* error) {
  for (const auto& instance : instances_) {
    if (!instance->render(frame, commands, error)) return false;
  }
  return true;
}

}  // namespace plainroot::plugins
