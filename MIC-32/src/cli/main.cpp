#include "mic32_types.hpp"
#include "json_writer.hpp"
#include "usb_probe.hpp"
#include "uac_probe.hpp"
#include "hid_listener.hpp"
#include "hardware_control.hpp"
#include "capture.hpp"
#include <iostream>
#include <fstream>
#include <cstring>
#include <chrono>
#include <thread>
#include <stdexcept>

using namespace mic32;

namespace {

bool parse_vidpid(const std::string& arg, uint16_t& vid, uint16_t& pid) {
    auto pos = arg.find(':');
    if (pos == std::string::npos) return false;
    vid = static_cast<uint16_t>(std::stoul(arg.substr(0, pos), nullptr, 16));
    pid = static_cast<uint16_t>(std::stoul(arg.substr(pos + 1), nullptr, 16));
    return true;
}

template<typename T>
std::string nullable_number(const std::optional<T>& value) {
    if (!value) return "null";
    std::ostringstream o;
    o << std::setprecision(9) << *value;
    return o.str();
}
std::string id_array(const std::vector<uint32_t>& ids) {
    std::ostringstream o; o << "[";
    for (size_t i = 0; i < ids.size(); ++i) { if (i) o << ","; o << ids[i]; }
    o << "]"; return o.str();
}
std::string build_full_json(uint16_t vid, uint16_t pid, bool exclusive_formats, bool redact,
    bool controls_only = false, const std::vector<usb::UsbDeviceReport>* cached = nullptr) {
    auto usb_devs = cached ? *cached : usb::enumerate_usb_targets(vid, pid, redact);
    if (usb_devs.size() > 1) throw std::runtime_error("Multiple matching devices; connect exactly one D-530.");
    std::string cid = usb_devs.empty() ? "" : usb_devs[0].container_id;
    auto audio_eps = uac::probe_audio_endpoints(cid, exclusive_formats, redact, !controls_only);
    auto hid_devs = controls_only ? std::vector<hid::HidCapsReport>{} : hid::enumerate_hid_targets(vid, pid, redact);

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
            << "      \"containerId\": \"" << json_escape(redact ? "[REDACTED_CONTAINER_ID]" : u.container_id) << "\",\n"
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
            << "      \"currentVolDb\": " << (a.volume_read_ok ? nullable_number(std::optional<float>{a.current_vol_db}) : "null") << ",\n"
            << "      \"currentMute\": " << (a.mute_read_ok ? (a.current_mute ? "true" : "false") : "null") << ",\n"
            << "      \"mixFormat\": \"" << json_escape(a.mix_format) << "\",\n"
            << "      \"topologyNodes\": [\n";
        for (size_t n = 0; n < a.topology_nodes.size(); ++n) {
            const auto& node = a.topology_nodes[n];
            out << "        {\"id\": " << node.id
                << ", \"name\": \"" << json_escape(node.name)
                << "\", \"subType\": \"" << json_escape(node.sub_type_guid)
                << "\", \"vol\": " << (node.has_volume_level ? "true" : "false")
                << ", \"mute\": " << (node.has_mute ? "true" : "false")
                << ", \"ks\": " << (node.has_ks_control ? "true" : "false")
                << ", \"muteState\": " << (node.mute_state ? (*node.mute_state ? "true" : "false") : "null")
                << ", \"incoming\": " << id_array(node.incoming)
                << ", \"outgoing\": " << id_array(node.outgoing)
                << ", \"deviceSpecific\": " << (node.device_specific ? "true" : "false")
                << ", \"propertyType\": " << nullable_number(node.property_type)
                << ", \"propertyReadHr\": " << nullable_number(node.property_read_hr)
                << ", \"propertyHex\": \"" << node.property_hex << "\""
                << ", \"channels\": [";
            for (size_t c = 0; c < node.levels.size(); ++c) {
                const auto& v = node.levels[c];
                if (c) out << ",";
                out << "{\"channel\":" << v.channel << ",\"levelDb\":" << nullable_number(v.level)
                    << ",\"minDb\":" << nullable_number(v.minimum)
                    << ",\"maxDb\":" << nullable_number(v.maximum)
                    << ",\"stepDb\":" << nullable_number(v.step) << "}";
            }
            out << "]}"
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
    if (FAILED(com.hr)) { std::cerr << "COM initialization failed.\n"; return 1; }
    try {

    // Write and recording commands use a strict, D-530-only parser.
    if (argc >= 2) {
        const std::string command=argv[1], subcmd=argc>2?argv[2]:"";
        const bool hardware=command=="hardware" && subcmd!="status" && subcmd!="watch";
        if(command=="hid" && subcmd=="input-probe") {
            if(argc!=3) throw std::invalid_argument("Usage: hid input-probe");
            auto devices=usb::enumerate_usb_targets(0x37D3,0x0047,true);
            if(devices.size()!=1||devices[0].container_id.empty()) throw std::runtime_error("Connect exactly one D-530");
            hid::probe_input_reports(); return 0;
        }
        if(command=="extension" && (subcmd=="ks-probe" || subcmd=="properties")) {
            if(argc!=3) throw std::invalid_argument("Usage: extension ks-probe");
            auto devices=usb::enumerate_usb_targets(0x37D3,0x0047,true);
            if(devices.size()!=1||devices[0].container_id.empty()) throw std::runtime_error("Connect exactly one D-530");
            uac::probe_ks_adapter(devices[0].container_id,subcmd=="properties"); return 0;
        }
        if(command=="analyze") {
            if(argc!=4 || std::string(argv[2])!="--input") throw std::invalid_argument("Usage: analyze --input file.wav");
            audio::analyze(argv[3]); return 0;
        }
        if(hardware || command=="capture") {
            auto devices=usb::enumerate_usb_targets(0x37D3,0x0047,true);
            if(devices.size()!=1 || devices[0].container_id.empty()) throw std::runtime_error("Connect exactly one D-530");
            if(hardware) {
                std::vector<std::string> args; for(int j=2;j<argc;++j) args.emplace_back(argv[j]);
                return uac::hardware_command(devices[0].container_id,args);
            }
            unsigned rate=192000,bits=24,seconds=10; bool exclusive=false; std::string path;
            auto number=[](const std::string& s) {
                size_t pos=0; auto n=std::stoul(s,&pos);
                if(pos!=s.size()||n>1000000UL) throw std::invalid_argument("Invalid numeric argument");
                return static_cast<unsigned>(n);
            };
            for(int j=2;j<argc;++j) {
                std::string arg=argv[j];
                if(arg=="--exclusive") exclusive=true;
                else if(arg=="--rate" && j+1<argc) rate=number(argv[++j]);
                else if(arg=="--bits" && j+1<argc) bits=number(argv[++j]);
                else if(arg=="--seconds" && j+1<argc) seconds=number(argv[++j]);
                else if(arg=="--out" && j+1<argc) path=argv[++j];
                else throw std::invalid_argument("Unknown or incomplete capture option");
            }
            if(!exclusive) throw std::invalid_argument("Explicit --exclusive is required");
            audio::capture(devices[0].container_id,rate,bits,seconds,path); return 0;
        }
    }

    uint16_t vid = 0x37D3;
    uint16_t pid = 0x0047;
    bool exclusive_test = false;
    bool redact = true;
    uint32_t listen_sec = 60;
    uint32_t interval_ms = 250;
    std::string out_file;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vidpid") == 0 && i + 1 < argc) {
            if (!parse_vidpid(argv[++i], vid, pid)) throw std::invalid_argument("Invalid VID:PID");
        } else if (strcmp(argv[i], "--exclusive-test") == 0) {
            exclusive_test = true;
        } else if (strcmp(argv[i], "--no-redact") == 0) {
            redact = false;
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            listen_sec = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
            interval_ms = static_cast<uint32_t>(std::stoul(argv[++i]));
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
                  << "  export [--out diagnostic.json] [--no-redact]\n"
                  << "  hardware status [--all]\n"
                  << "  hardware watch [--interval 250] [--seconds 120]\n"
                  << "  topology [--graph]\n"
                  << "  extension probe | extension ks-probe | extension properties (read-only)\n"
                  << "  hid input-probe (explicit GET_INPUT_REPORT, read-only)\n"
                  << "  hardware <mic|monitor|headphones> <status|volume DB|mute on/off>\n"
                  << "  hardware headphones balance <-100..100>\n"
                  << "  hardware verify-isolation\n"
                  << "  capture --rate 192000 --bits 24 --exclusive --seconds 10 --out test.wav\n"
                  << "  analyze --input test.wav\n";
        return 0;
    }

    std::string cmd = argv[1];
    if (cmd == "hid" && argc >= 3 && strcmp(argv[2], "listen") == 0) {
        auto events = hid::listen_passive_hid(vid, pid, listen_sec);
        std::cout << "Captured " << events.size() << " passive HID reports.\n";
        return 0;
    }

    const std::string sub = argc > 2 ? argv[2] : "";
    if (cmd == "hardware" || cmd == "extension" || cmd == "topology") {
        if ((cmd == "hardware" && sub != "status" && sub != "watch") ||
            (cmd == "extension" && sub != "probe"))
            throw std::invalid_argument("Unsupported hardware/extension command; read-only diagnostics only.");
        auto devices = usb::enumerate_usb_targets(vid, pid, redact);
        if (devices.size() != 1 || devices[0].container_id.empty())
            throw std::runtime_error("Expected exactly one matching device with valid container identity.");
        if (cmd == "hardware" && sub == "watch") {
            if (interval_ms < 100 || interval_ms > 10000 || listen_sec == 0 || listen_sec > 3600)
                throw std::invalid_argument("Watch requires interval 100..10000 ms and seconds 1..3600.");
            using clock = std::chrono::steady_clock;
            const auto start = clock::now();
            const auto end = start + std::chrono::seconds(listen_sec);
            std::string previous;
            unsigned changes = 0;
            do {
                auto snapshot = build_full_json(vid, pid, false, redact, true, &devices);
                if (snapshot != previous) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - start).count();
                    std::cout << "Snapshot at " << ms << " ms\n" << snapshot << std::flush;
                    previous = std::move(snapshot);
                    ++changes;
                }
                const auto next = clock::now() + std::chrono::milliseconds(interval_ms);
                std::this_thread::sleep_until(next < end ? next : end);
            } while (clock::now() < end);
            std::cout << "Watch complete: " << changes << " snapshots (including baseline).\n";
            return 0;
        }
        std::cout << build_full_json(vid, pid, false, redact, true, &devices);
        return 0;
    }
    if (cmd != "probe" && cmd != "formats" && cmd != "export")
        throw std::invalid_argument("Unknown command.");
    std::string json = build_full_json(vid, pid, exclusive_test, redact);
    if (cmd == "export" && !out_file.empty()) {
        std::ofstream f(out_file, std::ios::binary);
        f << json;
        f.close();
        if (!f) throw std::runtime_error("Diagnostic export failed");
        std::cout << "Exported diagnostic baseline to " << out_file << "\n";
    } else {
        std::cout << json;
    }

    return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
