#pragma once

#include "plugin_api.h"

#include <plainroot/render/render.h>

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace plainroot::plugins {

class PluginModule;

struct PluginModuleSpec {
  std::string path;
  std::map<std::string, std::string> settings;
};

class PluginInstance final {
 public:
  PluginInstance(const PluginInstance&) = delete;
  PluginInstance& operator=(const PluginInstance&) = delete;
  ~PluginInstance();

  bool create_views(const plainroot_plugin_host_v1* host, std::string* error);
  bool configure(const std::map<std::string, std::string>& settings,
                 std::string* error);
  bool update(const plainroot_plugin_frame_v1& frame, std::string* error);
  bool render(const plainroot_plugin_frame_v1& frame,
              render::CommandListV2* commands, std::string* error);
  std::size_t view_count() const { return views_.size(); }

 private:
  friend class PluginModule;
  PluginInstance(const PluginModule& module, void* instance);

  const PluginModule& module_;
  void* instance_ = nullptr;
  const plainroot_plugin_host_v1* host_ = nullptr;
  std::vector<void*> views_;
};

class PluginModule final {
 public:
  PluginModule() = default;
  PluginModule(const PluginModule&) = delete;
  PluginModule& operator=(const PluginModule&) = delete;
  PluginModule(PluginModule&& other) noexcept;
  PluginModule& operator=(PluginModule&& other) noexcept;
  ~PluginModule();

  static std::unique_ptr<PluginModule> load(const std::string& path,
                                             std::string* error);
  static std::unique_ptr<PluginModule> from_builtin(
      const plainroot_plugin_descriptor_v1* descriptor,
      std::string* error);

  const std::string& path() const { return path_; }
  const plainroot_plugin_descriptor_v1& descriptor() const { return *descriptor_; }
  std::unique_ptr<PluginInstance> create(const plainroot_plugin_host_v1* host,
                                         std::string* error) const;

 private:
  PluginModule(void* handle, std::string path,
               const plainroot_plugin_descriptor_v1* descriptor);
  void close();

  void* handle_ = nullptr;
  std::string path_;
  const plainroot_plugin_descriptor_v1* descriptor_ = nullptr;
};

class PluginRegistry final {
 public:
  bool load(const std::string& path, std::string* error);
  bool load_builtin(const plainroot_plugin_descriptor_v1* descriptor,
                    std::string* error);
  std::size_t size() const { return modules_.size(); }
  const PluginModule* find(const std::string& id) const;
  const std::vector<std::unique_ptr<PluginModule>>& modules() const {
    return modules_;
  }

 private:
  std::vector<std::unique_ptr<PluginModule>> modules_;
};

class PluginRuntime final {
 public:
  static std::unique_ptr<PluginRuntime> prepare(
      const std::vector<PluginModuleSpec>& plugins,
      const plainroot_plugin_host_v1* host, std::string* error);
  static std::unique_ptr<PluginRuntime> prepare_builtin(
      const plainroot_plugin_descriptor_v1* descriptor,
      const std::map<std::string, std::string>& settings,
      const plainroot_plugin_host_v1* host, std::string* error);
  bool reconfigure_builtin(const std::map<std::string, std::string>& settings, std::string* error);

  std::size_t size() const { return instances_.size(); }
  std::vector<std::string> plugin_ids() const;
  const std::map<std::string, std::string>* settings_for_plugin(
      const std::string& plugin_id) const;
  bool requires_audio() const;
  bool update(const plainroot_plugin_frame_v1& frame, std::string* error);
  bool render(const plainroot_plugin_frame_v1& frame,
              render::CommandListV2* commands, std::string* error);

 private:
  PluginRegistry registry_;
  std::vector<std::unique_ptr<PluginInstance>> instances_;
  std::map<std::string, std::map<std::string, std::string>> settings_by_plugin_;
};

}  // namespace plainroot::plugins
