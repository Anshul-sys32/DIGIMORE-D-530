#include "usb_probe.hpp"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <usbiodef.h>
#include <winioctl.h>
#include <usb.h>
#include <usbioctl.h>
#include <devpkey.h>
#include <cstdio>
#include <cwchar>

namespace mic32::usb {

namespace {

std::wstring get_devinst_string_prop(DEVINST dev, const DEVPROPKEY* key) {
    DEVPROPTYPE type = 0;
    ULONG size = 0;
    CM_Get_DevNode_PropertyW(dev, key, &type, nullptr, &size, 0);
    if (size == 0 || type != DEVPROP_TYPE_STRING) return L"";
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (CM_Get_DevNode_PropertyW(dev, key, &type, reinterpret_cast<PBYTE>(buf.data()), &size, 0) == CR_SUCCESS) {
        if (!buf.empty() && buf.back() == L'\0') buf.pop_back();
        return buf;
    }
    return L"";
}

std::wstring get_devinst_guid_prop(DEVINST dev, const DEVPROPKEY* key) {
    DEVPROPTYPE type = 0;
    GUID guid{};
    ULONG size = sizeof(GUID);
    if (CM_Get_DevNode_PropertyW(dev, key, &type, reinterpret_cast<PBYTE>(&guid), &size, 0) == CR_SUCCESS && type == DEVPROP_TYPE_GUID) {
        wchar_t str[64]{};
        StringFromGUID2(guid, str, 64);
        return str;
    }
    return L"";
}

bool parse_vid_pid_rev(const std::wstring& id, uint16_t& vid, uint16_t& pid, uint16_t& rev) {
    const wchar_t* v = wcsstr(id.c_str(), L"VID_");
    const wchar_t* p = wcsstr(id.c_str(), L"PID_");
    if (!v || !p) return false;
    vid = static_cast<uint16_t>(wcstoul(v + 4, nullptr, 16));
    pid = static_cast<uint16_t>(wcstoul(p + 4, nullptr, 16));
    const wchar_t* r = wcsstr(id.c_str(), L"REV_");
    rev = r ? static_cast<uint16_t>(wcstoul(r + 4, nullptr, 16)) : 0;
    return true;
}

std::vector<uint8_t> fetch_raw_config_descriptor(DEVINST dev, std::string& status_out) {
    DEVINST parent = 0;
    if (CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) {
        status_out = "ERROR: CM_Get_Parent failed";
        return {};
    }

    wchar_t parent_id[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Device_IDW(parent, parent_id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) {
        status_out = "ERROR: CM_Get_Device_IDW failed on hub";
        return {};
    }

    // Location info typically yields "Port_#0001.Hub_#0002"
    std::wstring loc = get_devinst_string_prop(dev, &DEVPKEY_Device_LocationInfo);
    ULONG port_num = 0;
    if (const wchar_t* port_ptr = wcsstr(loc.c_str(), L"Port_#")) {
        port_num = wcstoul(port_ptr + 6, nullptr, 10);
    }
    if (port_num == 0) {
        status_out = "UNAVAILABLE: Could not parse hub port number from LocationInfo";
        return {};
    }

    // Open USB Hub device interface
    HDEVINFO hub_set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_HUB, parent_id, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hub_set == INVALID_HANDLE_VALUE) {
        status_out = "ERROR: SetupDiGetClassDevsW for hub failed";
        return {};
    }

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);
    if (!SetupDiEnumDeviceInterfaces(hub_set, nullptr, &GUID_DEVINTERFACE_USB_HUB, 0, &if_data)) {
        SetupDiDestroyDeviceInfoList(hub_set);
        status_out = "ERROR: Hub interface not found";
        return {};
    }

    DWORD req_size = 0;
    SetupDiGetDeviceInterfaceDetailW(hub_set, &if_data, nullptr, 0, &req_size, nullptr);
    std::vector<uint8_t> detail_buf(req_size);
    auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detail_buf.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

    if (!SetupDiGetDeviceInterfaceDetailW(hub_set, &if_data, detail, req_size, nullptr, nullptr)) {
        SetupDiDestroyDeviceInfoList(hub_set);
        status_out = "ERROR: Hub interface detail failed";
        return {};
    }

    HANDLE hHub = CreateFileW(detail->DevicePath, GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    SetupDiDestroyDeviceInfoList(hub_set);
    if (hHub == INVALID_HANDLE_VALUE) {
        status_out = "ACCESS_DENIED: Cannot open USB Hub handle";
        return {};
    }

    // First query 9-byte configuration header to get wTotalLength
    constexpr size_t hdr_req_len = sizeof(USB_DESCRIPTOR_REQUEST) + sizeof(USB_CONFIGURATION_DESCRIPTOR);
    std::vector<uint8_t> req_buf(hdr_req_len, 0);
    auto* req = reinterpret_cast<PUSB_DESCRIPTOR_REQUEST>(req_buf.data());
    req->ConnectionIndex = port_num;
    req->SetupPacket.bmRequest = 0x80;
    req->SetupPacket.bRequest = USB_REQUEST_GET_DESCRIPTOR;
    req->SetupPacket.wValue = (USB_CONFIGURATION_DESCRIPTOR_TYPE << 8) | 0;
    req->SetupPacket.wIndex = 0;
    req->SetupPacket.wLength = sizeof(USB_CONFIGURATION_DESCRIPTOR);

    DWORD bytes_returned = 0;
    if (!DeviceIoControl(hHub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION,
                         req_buf.data(), (DWORD)req_buf.size(),
                         req_buf.data(), (DWORD)req_buf.size(), &bytes_returned, nullptr)) {
        CloseHandle(hHub);
        status_out = "ERROR: IOCTL header read failed (" + std::to_string(GetLastError()) + ")";
        return {};
    }

    auto* cfg_hdr = reinterpret_cast<PUSB_CONFIGURATION_DESCRIPTOR>(req->Data);
    uint16_t total_len = cfg_hdr->wTotalLength;
    if (total_len < sizeof(USB_CONFIGURATION_DESCRIPTOR) || total_len > 4096) {
        CloseHandle(hHub);
        status_out = "MALFORMED: Invalid wTotalLength=" + std::to_string(total_len);
        return {};
    }

    // Fetch full descriptor
    std::vector<uint8_t> full_buf(sizeof(USB_DESCRIPTOR_REQUEST) + total_len, 0);
    auto* full_req = reinterpret_cast<PUSB_DESCRIPTOR_REQUEST>(full_buf.data());
    full_req->ConnectionIndex = port_num;
    full_req->SetupPacket.bmRequest = 0x80;
    full_req->SetupPacket.bRequest = USB_REQUEST_GET_DESCRIPTOR;
    full_req->SetupPacket.wValue = (USB_CONFIGURATION_DESCRIPTOR_TYPE << 8) | 0;
    full_req->SetupPacket.wIndex = 0;
    full_req->SetupPacket.wLength = total_len;

    if (!DeviceIoControl(hHub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION,
                         full_buf.data(), (DWORD)full_buf.size(),
                         full_buf.data(), (DWORD)full_buf.size(), &bytes_returned, nullptr)) {
        CloseHandle(hHub);
        status_out = "ERROR: IOCTL full descriptor read failed";
        return {};
    }

    CloseHandle(hHub);
    status_out = "OK (" + std::to_string(total_len) + " bytes)";
    return std::vector<uint8_t>(full_req->Data, full_req->Data + total_len);
}

} // namespace

std::vector<UsbDeviceReport> enumerate_usb_targets(uint16_t target_vid, uint16_t target_pid, bool redact_paths) {
    std::vector<UsbDeviceReport> results;
    HDEVINFO dev_set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (dev_set == INVALID_HANDLE_VALUE) return results;

    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(dev_data);

    for (DWORD i = 0; SetupDiEnumDeviceInfo(dev_set, i, &dev_data); ++i) {
        wchar_t id_buf[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(dev_data.DevInst, id_buf, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) continue;

        uint16_t vid = 0, pid = 0, rev = 0;
        if (!parse_vid_pid_rev(id_buf, vid, pid, rev)) continue;
        if (target_vid != 0 && vid != target_vid) continue;
        if (target_pid != 0 && pid != target_pid) continue;

        // Focus on composite parent (no &MI_xx) or standalone device
        if (wcsstr(id_buf, L"&MI_") != nullptr) continue;

        UsbDeviceReport rep;
        rep.vid = vid;
        rep.pid = pid;
        rep.rev = rev;
        rep.instance_id = redact_paths ? "[REDACTED_INSTANCE_ID]" : wide_to_utf8(id_buf);
        rep.friendly_name = wide_to_utf8(get_devinst_string_prop(dev_data.DevInst, &DEVPKEY_Device_FriendlyName));
        if (rep.friendly_name.empty()) {
            rep.friendly_name = wide_to_utf8(get_devinst_string_prop(dev_data.DevInst, &DEVPKEY_Device_DeviceDesc));
        }
        rep.container_id = wide_to_utf8(get_devinst_guid_prop(dev_data.DevInst, &DEVPKEY_Device_ContainerId));
        rep.service = wide_to_utf8(get_devinst_string_prop(dev_data.DevInst, &DEVPKEY_Device_Service));
        rep.raw_config_descriptor = fetch_raw_config_descriptor(dev_data.DevInst, rep.descriptor_status);

        DEVINST child = 0;
        if (CM_Get_Child(&child, dev_data.DevInst, 0) == CR_SUCCESS) {
            do {
                wchar_t child_id[MAX_DEVICE_ID_LEN]{};
                if (CM_Get_Device_IDW(child, child_id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
                    std::wstring svc = get_devinst_string_prop(child, &DEVPKEY_Device_Service);
                    std::string entry = redact_paths ? "[CHILD_MI]" : wide_to_utf8(child_id);
                    entry += " (service=" + wide_to_utf8(svc) + ")";
                    rep.child_instances.push_back(entry);
                }
            } while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
        }

        results.push_back(std::move(rep));
    }

    SetupDiDestroyDeviceInfoList(dev_set);
    return results;
}

} // namespace mic32::usb