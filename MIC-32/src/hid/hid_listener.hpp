#pragma once
#include "mic32_types.hpp"

namespace mic32::hid {

struct HidCapsReport {
    std::string device_path;
    uint16_t vid = 0;
    uint16_t pid = 0;
    uint16_t version = 0;
    uint16_t usage_page = 0;
    uint16_t usage = 0;
    uint16_t input_report_byte_len = 0;
    uint16_t output_report_byte_len = 0;
    uint16_t feature_report_byte_len = 0;
};

struct HidPacketEvent {
    double monotonic_ms = 0.0;
    uint8_t report_id = 0;
    std::vector<uint8_t> raw_bytes;
};

std::vector<HidCapsReport> enumerate_hid_targets(uint16_t target_vid, uint16_t target_pid, bool redact_paths = true);
std::vector<HidPacketEvent> listen_passive_hid(uint16_t target_vid, uint16_t target_pid, uint32_t seconds);

void probe_input_reports();

} // namespace mic32::hid