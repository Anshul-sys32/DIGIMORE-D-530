#include "mic32_types.hpp"
#include "json_writer.hpp"
#include "usb_probe.hpp"
#include "uac_probe.hpp"
#include "hid_listener.hpp"
#include <iostream>
#include <fstream>
#include <cstring>

using namespace mic32;

namespace {

bool parse_vidpid(const std::string& arg, uint16_t& vid, uint16_t& pid) {
    auto pos = arg.find(':');
    if (pos == std::string::npos) return false;
    vid = static_cast<uint16_t>(std::stoul(arg.substr(0, pos), nullptr, 16));
    pid = static_cast<uint16_t>(std::stoul(arg.substr(pos + 1), nullptr, 16));
    return true;
}

std::string build_full_json(uint16_t vid, uint16_t pid, bool exclusive_formats, bool redact) {
    auto usb_devs = usb::enumerate_usb_targets(vid, pid, redact);
    std::string cid = usb_devs.empty() ? "" : usb_devs[0].container_id;
    auto audio_eps = uac::probe_audio_endpoints(cid, exclusive_formats, redact);
    auto hid_devs = hid::enumerate_hid_targets(vid, pid, redact);

    std::ostringstream out;
    out << "{\n  \"schemaVersion\": 1,\n";
    out << "  \"usbDevices\": [\n";
    for (size_t i = 0; i < usb_devs.size(); ++i) {
        const auto& u = usb_devs[i];
        out << "    {\n"
            << "      \"vid\": \"" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << u.vid << "\",\n"
            << "      \"pid\": \"" << std::setw(4) << u.pid << "\",\n"
            << "      \"revision\": \"" << std::setw(4) << u.rev << "\",\n" << std::dec
            << "      \"friendlyName\": \"" << json_escape(u.friendly_name) << "\",\n"
            << "      \"containerId\": \"" << json_escape(u.container_id) << "\",\n"
            << "      \"service\": \"" << json_escape(u.service) << "\",\n"
            << "      \"descriptorStatus\": \"" << json_escape(u.descriptor_status) << "\",\n"
            << "      \"rawConfigHex\": \"" << hex_bytes(u.raw_config_descriptor.data(), u.raw_config_descriptor.size()) << "\"\n"
            << "    }" << (i + 1 < usb_devs.size() ? "," : "") << "\n";
    }
    out << "  ],\n  \"audioEndpoints\": [\n";
    for (size_t i = 0; i < audio_eps.size(); ++i) {
        const auto& a = audio_eps[i];
        out << "    {\n"
            << "      \"flow\": \"" << a.flow << "\",\n"
            << "      \"state\": \"" << a.state << "\",\n"
            << "      \"friendlyName\": \"" << json_escape(a.friendly_name) << "\",\n"
            << "      \"hwSupportMask\": " << a.hw_support_mask << ",\n"
            << "      \"hwVolume\": " << (a.hw_volume ? "true" : "false") << ",\n"
            << "      \"hwMute\": " << (a.hw_mute ? "true" : "false") << ",\n"
            << "      \"volRangeDb\": [" << a.vol_min_db << ", " << a.vol_max_db << ", " << a.vol_step_db << "],\n"
            << "      \"currentVolDb\": " << a.current_vol_db << ",\n"
            << "      \"currentMute\": " << (a.current_mute ? "true" : "false") << ",\n"
            << "      \"mixFormat\": \"" << json_escape(a.mix_format) << "\",\n"
            << "      \"topologyNodes\": [\n";
        for (size_t n = 0; n < a.topology_nodes.size(); ++n) {
            const auto& node = a.topology_nodes[n];
            out << "        {\"id\": " << node.id
                << ", \"name\": \"" << json_escape(node.name)
                << "\", \"subType\": \"" << json_escape(node.sub_type_guid)
                << "\", \"vol\": " << (node.has_volume_level ? "true" : "false")
                << ", \"mute\": " << (node.has_mute ? "true" : "false")
                << ", \"ks\": " << (node.has_ks_control ? "true" : "false") << "}"
                << (n + 1 < a.topology_nodes.size() ? "," : "") << "\n";
        }
        out << "      ],\n      \"formats\": [\n";
        for (size_t f = 0; f < a.format_matrix.size(); ++f) {
            const auto& fm = a.format_matrix[f];
            out << "        {\"rate\": " << fm.sample_rate
                << ", \"ch\": " << fm.channels
                << ", \"bits\": " << fm.bits_per_sample
                << ", \"validBits\": " << fm.valid_bits
                << ", \"ext\": " << (fm.extensible ? "true" : "false")
                << ", \"mode\": \"" << fm.share_mode
                << "\", \"status\": \"" << fm.support_status
                << "\", \"hr\": \"0x" << std::hex << fm.hresult << std::dec << "\"}"
                << (f + 1 < a.format_matrix.size() ? "," : "") << "\n";
        }
        out << "      ]\n    }" << (i + 1 < audio_eps.size() ? "," : "") << "\n";
    }
    out << "  ],\n  \"hidCollections\": [\n";
    for (size_t i = 0; i < hid_devs.size(); ++i) {
        const auto& h = hid_devs[i];
        out << "    {\"usagePage\": \"0x" << std::hex << h.usage_page
            << "\", \"usage\": \"0x" << h.usage << std::dec
            << "\", \"inBytes\": " << h.input_report_byte_len
            << ", \"outBytes\": " << h.output_report_byte_len
            << ", \"featBytes\": " << h.feature_report_byte_len << "}"
            << (i + 1 < hid_devs.size() ? "," : "") << "\n";
    }
    out << "  ]\n}\n";
    return out.str();
}

} // namespace

int main(int argc, char* argv[]) {
    ComScope com;

    uint16_t vid = 0x37D3;
    uint16_t pid = 0x0047;
    bool exclusive_test = false;
    bool redact = true;
    uint32_t listen_sec = 60;
    std::string out_file;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vidpid") == 0 && i + 1 < argc) {
            parse_vidpid(argv[++i], vid, pid);
        } else if (strcmp(argv[i], "--exclusive-test") == 0) {
            exclusive_test = true;
        } else if (strcmp(argv[i], "--no-redact") == 0) {
            redact = false;
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            listen_sec = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_file = argv[++i];
        }
    }

    if (argc < 2) {
        std::cout << "Usage: mic32 <probe|topology|formats|hid|export> [options]\n"
                  << "  probe [--vidpid 37D3:0047] [--json]\n"
                  << "  topology [--vidpid 37D3:0047]\n"
                  << "  formats [--query-only | --exclusive-test]\n"
                  << "  hid listen [--seconds 60]\n"
                  << "  export [--out diagnostic.json] [--no-redact]\n";
        return 0;
    }

    std::string cmd = argv[1];
    if (cmd == "hid" && argc >= 3 && strcmp(argv[2], "listen") == 0) {
        auto events = hid::listen_passive_hid(vid, pid, listen_sec);
        std::cout << "Captured " << events.size() << " passive HID reports.\n";
        return 0;
    }

    std::string json = build_full_json(vid, pid, exclusive_test, redact);
    if (cmd == "export" && !out_file.empty()) {
        std::ofstream f(out_file, std::ios::binary);
        f << json;
        std::cout << "Exported diagnostic baseline to " << out_file << "\n";
    } else {
        std::cout << json;
    }

    return 0;
}