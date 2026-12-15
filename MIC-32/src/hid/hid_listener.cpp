#include "hid_listener.hpp"
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cstdio>
#include <algorithm>
#include <stdexcept>

namespace mic32::hid {

namespace {

struct MatchedHidPath {
    std::wstring path;
    HidCapsReport caps;
};

std::vector<MatchedHidPath> find_matching_hid_paths(uint16_t target_vid, uint16_t target_pid, bool redact_paths) {
    std::vector<MatchedHidPath> matches;
    GUID hid_guid{};
    HidD_GetHidGuid(&hid_guid);

    HDEVINFO set = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return matches;

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hid_guid, i, &if_data); ++i) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &if_data, nullptr, 0, &req, nullptr);
        if (req < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<uint8_t> buf(req);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (!SetupDiGetDeviceInterfaceDetailW(set, &if_data, detail, req, nullptr, nullptr)) continue;

        // Open query-only handle first (0 access) to inspect attributes safely
        HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr{};
        attr.Size = sizeof(attr);
        if (HidD_GetAttributes(h, &attr)) {
            if ((target_vid == 0 || attr.VendorID == target_vid) &&
                (target_pid == 0 || attr.ProductID == target_pid)) {

                PHIDP_PREPARSED_DATA preparsed = nullptr;
                if (HidD_GetPreparsedData(h, &preparsed) && preparsed) {
                    HIDP_CAPS caps{};
                    if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS) {
                        HidCapsReport rep;
                        rep.device_path = redact_paths ? "[REDACTED_HID_PATH]" : wide_to_utf8(detail->DevicePath);
                        rep.vid = attr.VendorID;
                        rep.pid = attr.ProductID;
                        rep.version = attr.VersionNumber;
                        rep.usage_page = caps.UsagePage;
                        rep.usage = caps.Usage;
                        rep.input_report_byte_len = caps.InputReportByteLength;
                        rep.output_report_byte_len = caps.OutputReportByteLength;
                        rep.feature_report_byte_len = caps.FeatureReportByteLength;
                        matches.push_back({detail->DevicePath, std::move(rep)});
                    }
                    HidD_FreePreparsedData(preparsed);
                }
            }
        }
        CloseHandle(h);
    }

    SetupDiDestroyDeviceInfoList(set);
    return matches;
}

} // namespace

std::vector<HidCapsReport> enumerate_hid_targets(uint16_t target_vid, uint16_t target_pid, bool redact_paths) {
    auto m = find_matching_hid_paths(target_vid, target_pid, redact_paths);
    std::vector<HidCapsReport> out;
    out.reserve(m.size());
    for (auto& item : m) out.push_back(std::move(item.caps));
    return out;
}

std::vector<HidPacketEvent> listen_passive_hid(uint16_t target_vid, uint16_t target_pid, uint32_t seconds) {
    std::vector<HidPacketEvent> events;
    auto matches = find_matching_hid_paths(target_vid, target_pid, false);
    if (matches.empty()) {
        fprintf(stderr, "No matching HID collection found.\n");
        return events;
    }

    // Prefer vendor page 0xFF01 if multiple collections exist
    size_t idx = 0;
    for (size_t i = 0; i < matches.size(); ++i) {
        if (matches[i].caps.usage_page == 0xFF01) { idx = i; break; }
    }

    const auto& target = matches[idx];
    if (target.caps.input_report_byte_len == 0) {
        fprintf(stderr, "Target HID collection has InputReportByteLength=0.\n");
        return events;
    }

    // Read-only shared handle (RE-02)
    HANDLE h = CreateFileW(target.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Failed to open read-only HID handle (err=%lu).\n", GetLastError());
        return events;
    }

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) { CloseHandle(h); return events; }
    LARGE_INTEGER freq{}, start{}, now{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);

    std::vector<uint8_t> buf(target.caps.input_report_byte_len, 0);
    const double deadline_ms = static_cast<double>(seconds) * 1000.0;

    fprintf(stderr, "Listening passively on HID UsagePage=0x%04X Usage=0x%04X (InputLen=%u) for %u s...\n",
            target.caps.usage_page, target.caps.usage, target.caps.input_report_byte_len, seconds);

    while (true) {
        QueryPerformanceCounter(&now);
        double elapsed_ms = (double)(now.QuadPart - start.QuadPart) * 1000.0 / (double)freq.QuadPart;
        if (elapsed_ms >= deadline_ms) break;

        ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD read_bytes = 0;

        BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &read_bytes, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD rem = static_cast<DWORD>(deadline_ms - elapsed_ms);
                DWORD wait_res = WaitForSingleObject(ev, rem > 0 ? rem : 1);
                if (wait_res != WAIT_OBJECT_0) {
                    CancelIoEx(h, &ov);
                    // Drain completion before releasing the OVERLAPPED or its buffer.
                    GetOverlappedResult(h, &ov, &read_bytes, TRUE);
                    break;
                }
                if (!GetOverlappedResult(h, &ov, &read_bytes, FALSE)) {
                    fprintf(stderr, "HID read interrupted/disconnected (err=%lu).\n", GetLastError());
                    break;
                }
            } else {
                fprintf(stderr, "HID ReadFile error (%lu).\n", err);
                break;
            }
        }

        if (read_bytes > 0 && read_bytes <= buf.size()) {
            QueryPerformanceCounter(&now);
            double ts_ms = (double)(now.QuadPart - start.QuadPart) * 1000.0 / (double)freq.QuadPart;
            HidPacketEvent pkt;
            pkt.monotonic_ms = ts_ms;
            pkt.report_id = buf[0];
            pkt.raw_bytes.assign(buf.begin(), buf.begin() + read_bytes);
            fprintf(stderr, "[%8.2f ms] ID=0x%02X (%lu B): %s\n",
                    ts_ms, pkt.report_id, read_bytes, hex_bytes(pkt.raw_bytes.data(), pkt.raw_bytes.size()).c_str());
            events.push_back(std::move(pkt));
        }
    }

    CloseHandle(ev);
    CloseHandle(h);
    return events;
}

void probe_input_reports() {
    auto matches=find_matching_hid_paths(0x37D3,0x0047,true);
    const MatchedHidPath* target=nullptr;
    for(const auto& m:matches) if(m.caps.usage_page==0xFF01&&m.caps.usage==1) {
        if(target) throw std::runtime_error("Multiple matching vendor HID collections");
        target=&m;
    }
    if(!target || target->caps.input_report_byte_len!=64) throw std::runtime_error("Expected D-530 vendor HID collection with 64-byte input buffer");
    HANDLE h=CreateFileW(target->path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE) throw std::runtime_error("Vendor HID read handle unavailable");
    struct Close { HANDLE h; ~Close(){CloseHandle(h);} } close{h};
    PHIDP_PREPARSED_DATA prep=nullptr;
    if(!HidD_GetPreparsedData(h,&prep)||!prep) throw std::runtime_error("HID preparsed data unavailable");
    struct Free { PHIDP_PREPARSED_DATA p; ~Free(){HidD_FreePreparsedData(p);} } free{prep};
    // Validate IDs against the live report descriptor via the HID parser.
    for(UCHAR id:{static_cast<UCHAR>(0x10),static_cast<UCHAR>(0x11)}) {
        std::vector<uint8_t> buf(target->caps.input_report_byte_len,0);
        const auto status=HidP_InitializeReportForID(HidP_Input,id,prep,reinterpret_cast<PCHAR>(buf.data()),static_cast<ULONG>(buf.size()));
        if(status!=HIDP_STATUS_SUCCESS) {
            printf("GET_INPUT_REPORT id=0x%02X not exposed by parser status=0x%08lX\n",id,static_cast<unsigned long>(status)); continue;
        }
        std::fill(buf.begin(),buf.end(),0); buf[0]=id;
        printf("GET_INPUT_REPORT id=0x%02X requesting current report...\n",id); fflush(stdout);
        if(HidD_GetInputReport(h,buf.data(),static_cast<ULONG>(buf.size()))) {
            printf("GET_INPUT_REPORT id=0x%02X success data=%s\n",id,hex_bytes(buf.data(),buf.size()).c_str());
        } else {
            DWORD error=GetLastError();
            printf("GET_INPUT_REPORT id=0x%02X failed win32=%lu\n",id,error);
        }
    }
    printf("No output/feature reports sent. Returned bytes have unknown semantics.\n");
}
} // namespace mic32::hid