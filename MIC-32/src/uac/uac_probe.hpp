#pragma once
#include "mic32_types.hpp"

namespace mic32::uac {

struct FormatTestResult {
    uint32_t sample_rate = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    uint16_t valid_bits = 0;
    bool extensible = false;
    std::string share_mode;
    std::string support_status;
    long hresult = 0;
    std::string closest_match;
};

struct ChannelLevel {
    uint32_t channel = 0;
    std::optional<float> level, minimum, maximum, step;
};

struct TopologyNodeInfo {
    uint32_t id = 0;
    std::string name;
    std::string sub_type_guid;
    bool has_volume_level = false;
    bool has_mute = false;
    bool has_ks_control = false;
    std::vector<ChannelLevel> levels;
    std::optional<bool> mute_state;
    std::vector<uint32_t> incoming, outgoing;
    bool device_specific = false;
    std::optional<uint16_t> property_type;
    std::string property_hex;
    std::optional<long> property_read_hr;
};

struct AudioEndpointReport {
    std::string endpoint_id;
    std::string flow; // Capture or Render
    std::string state; // Active, Disabled, NotPresent, Unplugged
    std::string friendly_name;
    std::string container_id;
    uint32_t hw_support_mask = 0;
    bool hw_volume = false;
    bool hw_mute = false;
    bool hw_meter = false;
    float vol_min_db = 0.0f;
    float vol_max_db = 0.0f;
    float vol_step_db = 0.0f;
    float current_vol_db = 0.0f;
    bool current_mute = false;
    bool volume_read_ok = false;
    bool mute_read_ok = false;
    std::string mix_format;
    std::vector<TopologyNodeInfo> topology_nodes;
    std::vector<FormatTestResult> format_matrix;
};

std::vector<AudioEndpointReport> probe_audio_endpoints(
    const std::string& filter_container_id,
    bool run_exclusive_probe,
    bool redact_ids = true, bool include_formats = true);

} // namespace mic32::uac