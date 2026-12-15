#include "uac_probe.hpp"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <devicetopology.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <cstdio>
#include <cmath>
#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace mic32::uac {

namespace {

std::string state_to_string(DWORD state) {
    switch (state) {
        case DEVICE_STATE_ACTIVE: return "ACTIVE";
        case DEVICE_STATE_DISABLED: return "DISABLED";
        case DEVICE_STATE_NOTPRESENT: return "NOTPRESENT";
        case DEVICE_STATE_UNPLUGGED: return "UNPLUGGED";
        default: return "UNKNOWN";
    }
}

std::string format_wave_summary(const WAVEFORMATEX* wfx) {
    if (!wfx) return "null";
    char buf[128]{};
    uint16_t valid = wfx->wBitsPerSample;
    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
        auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        valid = ext->Samples.wValidBitsPerSample;
    }
    snprintf(buf, sizeof(buf), "%u Hz, %u ch, %u-bit container (%u-bit valid), tag=0x%04X",
             wfx->nSamplesPerSec, wfx->nChannels, wfx->wBitsPerSample, valid, wfx->wFormatTag);
    return buf;
}

WAVEFORMATEXTENSIBLE make_pcm_format(uint32_t rate, uint16_t ch, uint16_t container_bits, uint16_t valid_bits, bool extensible) {
    WAVEFORMATEXTENSIBLE wfx{};
    wfx.Format.wFormatTag = extensible ? WAVE_FORMAT_EXTENSIBLE : WAVE_FORMAT_PCM;
    wfx.Format.nChannels = ch;
    wfx.Format.nSamplesPerSec = rate;
    wfx.Format.wBitsPerSample = container_bits;
    wfx.Format.nBlockAlign = (ch * container_bits) / 8;
    wfx.Format.nAvgBytesPerSec = rate * wfx.Format.nBlockAlign;
    wfx.Format.cbSize = extensible ? 22 : 0;
    if (extensible) {
        wfx.Samples.wValidBitsPerSample = valid_bits;
        wfx.dwChannelMask = (ch == 1) ? KSAUDIO_SPEAKER_MONO : KSAUDIO_SPEAKER_STEREO;
        wfx.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    }
    return wfx;
}

std::vector<TopologyNodeInfo> inspect_topology(IMMDevice* dev) {
    std::vector<TopologyNodeInfo> nodes;
    ComPtr<IDeviceTopology> topo;
    if (FAILED(dev->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, &topo))) return nodes;

    ComPtr<IConnector> ep_conn;
    if (FAILED(topo->GetConnector(0, &ep_conn))) return nodes;

    ComPtr<IConnector> dev_conn;
    if (FAILED(ep_conn->GetConnectedTo(&dev_conn))) return nodes;

    ComPtr<IPart> part;
    if (FAILED(dev_conn.As(&part))) return nodes;

    ComPtr<IDeviceTopology> hw_topo;
    if (FAILED(part->GetTopologyObject(&hw_topo))) return nodes;

    UINT subunit_count = 0;
    hw_topo->GetSubunitCount(&subunit_count);
    for (UINT i = 0; i < subunit_count; ++i) {
        ComPtr<ISubunit> sub;
        if (FAILED(hw_topo->GetSubunit(i, &sub))) continue;
        ComPtr<IPart> sub_part;
        if (FAILED(sub.As(&sub_part))) continue;

        TopologyNodeInfo info;
        sub_part->GetLocalId(&info.id);

        LPWSTR name = nullptr;
        if (SUCCEEDED(sub_part->GetName(&name)) && name) {
            info.name = wide_to_utf8(name);
            CoTaskMemFree(name);
        }

        GUID sub_guid{};
        if (SUCCEEDED(sub_part->GetSubType(&sub_guid))) {
            wchar_t gbuf[64]{};
            StringFromGUID2(sub_guid, gbuf, 64);
            info.sub_type_guid = wide_to_utf8(gbuf);
        }

        ComPtr<IAudioVolumeLevel> vol;
        info.has_volume_level = SUCCEEDED(sub_part->Activate(CLSCTX_ALL, __uuidof(IAudioVolumeLevel), &vol));

        ComPtr<IAudioMute> mute;
        info.has_mute = SUCCEEDED(sub_part->Activate(CLSCTX_ALL, __uuidof(IAudioMute), &mute));

        ComPtr<IKsControl> ks;
        info.has_ks_control = SUCCEEDED(sub_part->Activate(CLSCTX_ALL, __uuidof(IKsControl), &ks));

        if (vol) {
            UINT channels = 0;
            if (SUCCEEDED(vol->GetChannelCount(&channels)) && channels <= 64) {
                for (UINT c = 0; c < channels; ++c) {
                    ChannelLevel level;
                    level.channel = c;
                    float v = 0, lo = 0, hi = 0, step = 0;
                    if (SUCCEEDED(vol->GetLevel(c, &v)) && std::isfinite(v)) level.level = v;
                    if (SUCCEEDED(vol->GetLevelRange(c, &lo, &hi, &step)) &&
                        std::isfinite(lo) && std::isfinite(hi) && std::isfinite(step)) {
                        level.minimum = lo; level.maximum = hi; level.step = step;
                    }
                    info.levels.push_back(level);
                }
            }
        }
        if (mute) {
            BOOL value = FALSE;
            if (SUCCEEDED(mute->GetMute(&value))) info.mute_state = value != FALSE;
        }
        auto read_edges = [&](bool incoming, std::vector<uint32_t>& ids) {
            ComPtr<IPartsList> parts;
            HRESULT hr = incoming ? sub_part->EnumPartsIncoming(&parts) : sub_part->EnumPartsOutgoing(&parts);
            UINT count = 0;
            if (FAILED(hr) || !parts || FAILED(parts->GetCount(&count))) return;
            for (UINT k = 0; k < count; ++k) {
                ComPtr<IPart> adjacent;
                UINT id = 0;
                if (SUCCEEDED(parts->GetPart(k, &adjacent)) && adjacent && SUCCEEDED(adjacent->GetLocalId(&id)))
                    ids.push_back(id);
            }
            std::sort(ids.begin(), ids.end());
        };
        read_edges(true, info.incoming);
        read_edges(false, info.outgoing);
        ComPtr<IDeviceSpecificProperty> specific;
        info.device_specific = SUCCEEDED(sub_part->Activate(CLSCTX_ALL, __uuidof(IDeviceSpecificProperty), &specific));
        if (specific) {
            VARTYPE type = VT_EMPTY;
            if (SUCCEEDED(specific->GetType(&type))) {
                info.property_type = type;
                switch (type) {
                case VT_I1: case VT_UI1: case VT_I2: case VT_UI2:
                case VT_I4: case VT_UI4: case VT_INT: case VT_UINT:
                case VT_I8: case VT_UI8: case VT_R4: case VT_R8: case VT_BOOL: {
                    uint8_t bytes[16]{};
                    DWORD size = sizeof(bytes);
                    HRESULT hr = specific->GetValue(bytes, &size);
                    info.property_read_hr = hr;
                    if (SUCCEEDED(hr) && size <= sizeof(bytes)) info.property_hex = hex_bytes(bytes, size);
                    break;
                }
                default: break;
                }
            }
        }
        nodes.push_back(std::move(info));
    }
    return nodes;
}

std::vector<FormatTestResult> run_format_matrix(IMMDevice* dev, bool is_capture, bool test_exclusive) {
    std::vector<FormatTestResult> results;
    ComPtr<IAudioClient> client;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) return results;

    const uint32_t rates[] = {44100, 48000, 96000, 192000};
    const uint16_t ch = is_capture ? 1 : 2;

    struct Cand { uint16_t cont; uint16_t valid; bool ext; };
    const Cand cands[] = {
        {16, 16, false},
        {16, 16, true},
        {24, 24, false},
        {24, 24, true},
        {32, 24, true}
    };

    for (uint32_t rate : rates) {
        if (!is_capture && rate > 48000) continue; // Descriptor playback advertises 44.1/48 kHz
        for (const auto& c : cands) {
            WAVEFORMATEXTENSIBLE fmt = make_pcm_format(rate, ch, c.cont, c.valid, c.ext);

            // 1. Shared mode query
            {
                FormatTestResult r;
                r.sample_rate = rate;
                r.channels = ch;
                r.bits_per_sample = c.cont;
                r.valid_bits = c.valid;
                r.extensible = c.ext;
                r.share_mode = "SHARED";

                WAVEFORMATEX* closest = nullptr;
                HRESULT hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &fmt.Format, &closest);
                r.hresult = hr;
                if (hr == S_OK) r.support_status = "EXACT_MATCH";
                else if (hr == S_FALSE) {
                    r.support_status = "CLOSEST_MATCH";
                    r.closest_match = format_wave_summary(closest);
                } else {
                    r.support_status = "UNSUPPORTED";
                }
                if (closest) CoTaskMemFree(closest);
                results.push_back(std::move(r));
            }

            // 2. Exclusive mode query (optional explicit flag)
            if (test_exclusive) {
                FormatTestResult r;
                r.sample_rate = rate;
                r.channels = ch;
                r.bits_per_sample = c.cont;
                r.valid_bits = c.valid;
                r.extensible = c.ext;
                r.share_mode = "EXCLUSIVE";

                HRESULT hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &fmt.Format, nullptr);
                r.hresult = hr;
                if (hr == S_OK) r.support_status = "EXACT_MATCH";
                else if (hr == AUDCLNT_E_DEVICE_IN_USE) r.support_status = "BUSY_IN_USE";
                else r.support_status = "UNSUPPORTED";
                results.push_back(std::move(r));
            }
        }
    }
    return results;
}

} // namespace

std::vector<AudioEndpointReport> probe_audio_endpoints(
    const std::string& filter_container_id,
    bool run_exclusive_probe,
    bool redact_ids, bool include_formats) {

    std::vector<AudioEndpointReport> reports;
    if (filter_container_id.empty()) return reports;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return reports;
    }

    const EDataFlow flows[] = {eCapture, eRender};
    for (EDataFlow flow : flows) {
        ComPtr<IMMDeviceCollection> coll;
        if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL, &coll))) continue;

        UINT count = 0;
        coll->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(coll->Item(i, &dev))) continue;

            ComPtr<IPropertyStore> props;
            if (FAILED(dev->OpenPropertyStore(STGM_READ, &props))) continue;

            PROPVARIANT pv_cid;
            PropVariantInit(&pv_cid);
            std::string cid;
            if (SUCCEEDED(props->GetValue(PKEY_Device_ContainerId, &pv_cid)) && pv_cid.vt == VT_CLSID && pv_cid.puuid) {
                wchar_t gbuf[64]{};
                StringFromGUID2(*pv_cid.puuid, gbuf, 64);
                cid = wide_to_utf8(gbuf);
            }
            PropVariantClear(&pv_cid);

            if (!filter_container_id.empty() && cid != filter_container_id) continue;

            AudioEndpointReport rep;
            rep.flow = (flow == eCapture) ? "Capture" : "Render";
            rep.container_id = cid;

            DWORD state = 0;
            dev->GetState(&state);
            rep.state = state_to_string(state);

            LPWSTR ep_id = nullptr;
            if (SUCCEEDED(dev->GetId(&ep_id)) && ep_id) {
                rep.endpoint_id = redact_ids ? "[REDACTED_ENDPOINT_ID]" : wide_to_utf8(ep_id);
                CoTaskMemFree(ep_id);
            }

            PROPVARIANT pv_name;
            PropVariantInit(&pv_name);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv_name)) && pv_name.vt == VT_LPWSTR && pv_name.pwszVal) {
                rep.friendly_name = wide_to_utf8(pv_name.pwszVal);
            }
            PropVariantClear(&pv_name);

            ComPtr<IAudioEndpointVolume> ep_vol;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &ep_vol))) {
                DWORD mask = 0;
                if (SUCCEEDED(ep_vol->QueryHardwareSupport(&mask))) {
                    rep.hw_support_mask = mask;
                    rep.hw_volume = (mask & ENDPOINT_HARDWARE_SUPPORT_VOLUME) != 0;
                    rep.hw_mute = (mask & ENDPOINT_HARDWARE_SUPPORT_MUTE) != 0;
                    rep.hw_meter = (mask & ENDPOINT_HARDWARE_SUPPORT_METER) != 0;
                }
                ep_vol->GetVolumeRange(&rep.vol_min_db, &rep.vol_max_db, &rep.vol_step_db);
                rep.volume_read_ok = SUCCEEDED(ep_vol->GetMasterVolumeLevel(&rep.current_vol_db)) && std::isfinite(rep.current_vol_db);
                BOOL muted = FALSE;
                rep.mute_read_ok = SUCCEEDED(ep_vol->GetMute(&muted));
                rep.current_mute = (muted != FALSE);
            }

            if (include_formats && state == DEVICE_STATE_ACTIVE) {
                ComPtr<IAudioClient> client;
                if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
                    WAVEFORMATEX* mix = nullptr;
                    if (SUCCEEDED(client->GetMixFormat(&mix)) && mix) {
                        rep.mix_format = format_wave_summary(mix);
                        CoTaskMemFree(mix);
                    }
                }
                rep.format_matrix = run_format_matrix(dev.Get(), flow == eCapture, run_exclusive_probe);
            }

            rep.topology_nodes = inspect_topology(dev.Get());
            reports.push_back(std::move(rep));
        }
    }

    return reports;
}

} // namespace mic32::uac