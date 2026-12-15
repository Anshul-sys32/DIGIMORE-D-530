#pragma once
#include "mic32_types.hpp"

namespace mic32::usb {

struct UsbDeviceReport {
    std::string instance_id;
    std::string friendly_name;
    std::string container_id;
    std::string service;
    uint16_t vid = 0;
    uint16_t pid = 0;
    uint16_t rev = 0;
    std::vector<uint8_t> raw_config_descriptor;
    std::string descriptor_status;
    std::vector<std::string> child_instances;
};

std::vector<UsbDeviceReport> enumerate_usb_targets(uint16_t target_vid, uint16_t target_pid, bool redact_paths = true);

} // namespace mic32::usb