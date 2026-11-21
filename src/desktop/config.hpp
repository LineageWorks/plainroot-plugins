#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace plainroot::plugins::desktop {

enum class Kind { clock, weather, visualizer };

struct Widget {
  Kind kind;
  std::string id;
  std::string output;
  int x{}, y{}, width{}, height{};
  std::string time_format;
  std::string location;
  double latitude{}, longitude{};
  int bar_count{};
  std::filesystem::path service_script, widget_script;
};

std::filesystem::path default_config();
std::filesystem::path package_root();
std::vector<Widget> load_config(const std::filesystem::path& path);
const Widget& find_widget(const std::vector<Widget>& widgets, const std::string& id);

}
