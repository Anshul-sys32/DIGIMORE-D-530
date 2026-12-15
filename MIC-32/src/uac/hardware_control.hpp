#pragma once
#include "mic32_types.hpp"
namespace mic32::uac {
int hardware_command(const std::string& container, const std::vector<std::string>& args);
}
