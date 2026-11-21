#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <variant>

namespace plainroot::plugins::desktop {

using Inputs = std::map<std::string, std::variant<std::string, int, double>>;
using Bindings = std::map<std::string, std::string>;
Bindings evaluate_service(const std::filesystem::path& script, const Inputs& inputs);

}
