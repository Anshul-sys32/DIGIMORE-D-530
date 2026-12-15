#pragma once
#include "mic32_types.hpp"
namespace mic32::audio {
void capture(const std::string& container, unsigned rate, unsigned bits, unsigned seconds, const std::string& path);
void analyze(const std::string& path);
}
