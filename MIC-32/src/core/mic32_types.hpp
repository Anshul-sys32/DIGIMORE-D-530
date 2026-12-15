#pragma once
#include <windows.h>
#include <objbase.h>
#include <cstdint>
#include <string>
#include <vector>
#include <optional>

namespace mic32 {

enum class ErrorCode {
    OK = 0,
    UNSUPPORTED,
    BUSY,
    DISCONNECTED,
    ACCESS_DENIED,
    TIMEOUT,
    UNVERIFIED,
    NEEDS_RESTART,
    DRIVER_ERROR,
    INVALID_ARG
};

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

inline std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::string hex_bytes(const uint8_t* data, size_t len) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 3);
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) out.push_back(' ');
        out.push_back(hex[(data[i] >> 4) & 0xF]);
        out.push_back(hex[data[i] & 0xF]);
    }
    return out;
}

} // namespace mic32