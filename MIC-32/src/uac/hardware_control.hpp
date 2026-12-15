#pragma once
#include "mic32_types.hpp"
#include <array>
namespace mic32::uac {
struct UiChannel { float value=0, minimum=0, maximum=0, step=0; };
struct UiState {
    std::array<UiChannel,4> channels{};
    std::array<bool,3> muted{};
    std::optional<float> peak;
};
UiState read_ui_state(const std::string& container);
UiState set_ui_channel(const std::string& container, unsigned channel, float value);
UiState set_ui_mute(const std::string& container, unsigned domain, bool mute);
UiState apply_ui_profile(const std::string& container, const UiState& profile);
void probe_ks_adapter(const std::string& container, bool extension_details=false);
int hardware_command(const std::string& container, const std::vector<std::string>& args);
}
