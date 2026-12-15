# DIGIMORE D-530 — MIC-32

![Platform](https://img.shields.io/badge/platform-Windows%2011%20x64-0078D4)
![Status](https://img.shields.io/badge/status-hardware%20research-orange)
![License](https://img.shields.io/badge/license-proprietary%20freeware-blue)
![Price](https://img.shields.io/badge/price-free-brightgreen)

An unofficial, hardware-first microphone management project for people who bought the DIGIMORE D-530 and discovered that it has no dedicated control application.

MIC-32 aims to expose the microphone's native controls, investigate its onboard DSP and proprietary communication protocol, and provide optional software audio enhancements where hardware features are unavailable.

**Free for everyone to use, including personal and commercial use.** No paid feature tiers, subscriptions or mandatory online account are planned. Source code is governed by the [proprietary freeware license](LICENSE), not an open-source license.

> **Development status:** Research and planning. The hardware data below comes from a real D-530 USB descriptor report and Windows device enumeration. No downloadable application, custom driver, verified proprietary commands or hardware DSP controls have been released yet.

## Hardware identification

| Property | Observed value |
| --- | --- |
| Device | DIGIMORE D-530 |
| USB vendor | JinAudio Technology (Shanghai) Co., Ltd. |
| Manufacturer string | JinAudio |
| VID:PID | `37D3:0047` |
| Device revision | `0001` |
| USB | USB 2.0 Full-Speed (12 Mbit/s) |
| Power | Bus-powered, 100 mA declared |
| USB Audio Class | UAC 1.0 |
| HID | HID 1.11, vendor-defined usage page `FF01`, usage `0001` |
| Configuration | 1 configuration, 4 interfaces |
| Windows drivers | `usbccgp.sys`, `usbaudio.sys`, `hidusb.sys` |
| Reference platform | Windows 11 x64 (build 26100 driver family) |
| Exact chipset / firmware | Unknown |

The [JinAudio USB microphone reference design](https://en.jinaudio.com/solution/1.html) is a useful research lead, not proof of the exact chip or enabled effects in this device.

### USB interfaces

| Interface | Alternate settings / function | Endpoint |
| --- | --- | --- |
| 0 | AudioControl, UAC 1.0 | Default control pipe |
| 1 | Audio playback: 0 idle, 1 stereo 16-bit, 2 stereo packed 24-bit | `0x01` OUT, isochronous |
| 2 | Audio capture: 0 idle, 1 mono 16-bit, 2 mono packed 24-bit | `0x82` IN, isochronous |
| 3 | Vendor-defined HID, bidirectional | `0x83` IN / `0x03` OUT, interrupt |

HID endpoints advertise 64-byte maximum packets and a 2 ms interval. USB audio endpoints advertise 1 ms intervals and sampling-frequency control. Maximum capture packet sizes are 384 bytes for 16-bit and 576 bytes for 24-bit; maximum playback packet sizes are 192 and 288 bytes respectively.

## Audio formats

| Capture rate | 16-bit mono | 24-bit mono |
| --- | --- | --- |
| 44.1 kHz | Advertised / Windows endpoint listed | Advertised |
| 48 kHz | Advertised / Windows endpoint listed | Advertised |
| 96 kHz | Advertised / Windows endpoint listed | Advertised |
| 192 kHz | Advertised / Windows endpoint listed | Advertised |

Playback advertises 44.1 and 48 kHz, stereo, at both 16 and packed 24 bits.

**Important:** The USB descriptors advertise 24-bit/192 kHz capture, but the initial Windows endpoint report only listed 16-bit formats. Actual 24-bit streaming and effective ADC resolution remain unverified. The headphone playback endpoint was not present in the initial Windows endpoint list. Both issues require investigation. Host-side conversion to 24-bit does not recover missing source precision.

## Hardware audio topology

```mermaid
flowchart TD
    M["Microphone terminal 0x02"] --> C["Capture feature unit 0x22"]
    C --> X["Vendor extension 0x25"]
    X --> U["USB streaming terminal 0x12 / EP 0x82"]
    M --> S["Sidetone feature unit 0x23"]
    S --> MX["Mixer 0x24"]
    P["PC playback terminal 0x01 / EP 0x01"] --> MX
    MX --> H["Headphone feature unit 0x21"]
    H --> O["Headphone terminal 0x11"]
```

| Unit | Descriptor-advertised function |
| --- | --- |
| `0x22` | Master capture mute and volume |
| `0x23` | Independent monitor-path mute and volume |
| `0x24` | Fixed mixing of monitor and PC playback; no programmable matrix advertised |
| `0x21` | Master headphone mute; left/right channel volume |
| `0x25` | Vendor extension code `0x37D3`; purpose and accessible controls unknown |

Standard UAC 1.0 requests include GET_CUR (81), GET_MIN (82), GET_MAX (83), GET_RES (84), and SET_CUR (01), in hexadecimal. Production access should use supported Windows interfaces rather than bypassing the active class driver. Volume is not necessarily analog preamp gain.

### Independent physical knobs and control isolation (Phase 2 requirement)

The reference D-530 has two physical knobs, one for microphone level and one for headphones. Their exact firmware-side mappings and whether their positions are visible to Windows are not yet verified. Do not infer a mapping from the knob labels, topology node order or matching numerical values.

- Keep three distinct logical control domains: **capture** (UAC feature unit 0x22), **direct monitor/sidetone** (0x23), and **headphone output** (0x21). Do not alias capture and sidetone simply because both originate from the microphone capsule. Do not alias sidetone and headphone output simply because both affect what is heard in headphones.
- The diagnostic run reported hardware capture volume -24 to 0 dB and headphone endpoint volume -48 to 0 dB, both in 0.0625 dB increments; sidetone range is unknown. Discover ranges and channel counts independently at runtime. A coincident numerical value is valid; shared storage or unintended cross-control writes are not.
- Identify controls by physical device/container, verified topology path and control identity, not by display name, array order or hard-coded Windows local node ID. Maintain independent current values, mute states, ranges, change notifications, and profile fields. Headphone left/right channel settings must not affect capture.
- For each physical knob, take a baseline of all reachable volume/mute nodes, move only that knob through several positions, observe endpoint notifications and poll topology readbacks, and compare capture signal level and headphone/monitor output with controlled low-level test signals as appropriate. Repeat in both directions and with the other knob fixed. A knob may operate locally without updating the Windows control value or emitting HID reports.
- For each software setter, snapshot other reachable control states, set only the intended verified control, read back every reachable domain and restore the original state after testing. Test capture-only changes against sidetone and headphone controls, headphone-only changes against capture and sidetone, and sidetone-only changes against capture and headphone controls. Distinguish expected audible downstream effects from unintended changes to independent control values.
- Hardware isolation acceptance gate: no software setter writes another domain implicitly. If observed firmware coupling, shared controls or inaccessible knob positions prevent independence or synchronization, expose that limitation explicitly; disable unsupported independent setters rather than simulate hardware values. Physical knob changes must never trigger a software feedback loop or an automatic write to another domain.
- The headphone endpoint was disabled during the first diagnostic run; enable it for optional playback tests without changing the default output. Do not require it to be enabled for ordinary microphone capture control.

## Proprietary HID interface

| Report ID | Direction | Payload | Wire report size |
| --- | --- | ---: | ---: |
| `0x10` | Device to host | 15 bytes | 16 bytes |
| `0x11` | Device to host | 63 bytes | 64 bytes |
| `0x50` | Host to device | 15 bytes | 16 bytes |
| `0x51` | Host to device | 63 bytes | 64 bytes |

Report descriptor length: 49 bytes. No HID Feature Reports are declared. Windows HID buffers may be padded to the collection's maximum report length; implementations must validate report IDs and lengths.

```text
06 01 FF 09 01 A1 01 A1 02 15 80 25 7F 75 08
85 10 95 0F 09 44 81 22 85 11 95 3F 09 45 81 22
85 50 95 0F 09 54 91 22 85 51 95 3F 09 55 91 22 C0 C0
```

The report structure confirms bidirectional communication, **not** the meaning of command payloads. Start with passive listening, correlate physical control events, look for legitimate vendor documentation or utilities, and document reproducible command/response evidence. Do not send arbitrary output reports, perform blind command fuzzing or flash firmware.

## Feature scope

| Capability | Status |
| --- | --- |
| Capture mute and volume | Advertised; verify Windows access |
| Independent sidetone mute and volume | Advertised; verify access and independence |
| Headphone mute, volume and balance | Advertised; verify playback endpoint and access |
| 16/24-bit capture and rate selection | Advertised; actual 24-bit negotiation pending |
| Native noise suppression control | Research; device marketed with noise reduction |
| Onboard EQ, AGC, compressor, limiter, filters, echo/reverb | Unverified; dependent on firmware |
| Physical button events, lighting, persistent settings | Unverified; dependent on HID protocol and physical hardware |
| Host EQ, filters, de-esser, noise gate, compressor, limiter | Planned software fallback |
| AI denoising, voice isolation, acoustic echo cancellation | Planned optional host DSP |
| Waveform, spectrum, clipping, latency and bit-depth diagnostics | Planned |
| Profiles, hotkeys, hotplug recovery and device state synchronization | Planned |
| System-wide effects and virtual microphone | Optional later milestones |

A capability is only called verified after a repeatable test on the reference revision. Unknown hardware controls must remain disabled in production. Physical cardioid pattern and ADC limits cannot be changed by software.

## Architecture and driver strategy

```mermaid
flowchart TD
    UI["Desktop control panel / CLI"] --> Core["C++ native core / capability registry"]
    Core --> UAC["Core Audio / DeviceTopology / KS"]
    Core --> HID["HIDAPI or native Windows HID"]
    Core --> DSP["Optional WASAPI host DSP"]
    UAC --> Audio["Microsoft USB Audio driver"]
    HID --> Driver["Microsoft HID driver"]
    Audio --> Mic["DIGIMORE D-530"]
    Driver --> Mic
    Audio --> DSP
    DSP --> Out["Optional APO / virtual endpoint / application SDK"]
```

- Preserve the Microsoft inbox audio and HID drivers by default.
- Discover physical devices through SetupAPI/Configuration Manager; correlate endpoints using device container identity.
- Use Core Audio, DeviceTopology and Kernel Streaming for exposed hardware properties; compare Windows volume ranges and hardware support against observed signal changes.
- Probe WASAPI shared/exclusive format support, including PCM and WAVEFORMATEXTENSIBLE, before diagnosing missing packed 24-bit support. Verify capture and sustained stream stability.
- Implement HID input monitoring with cancellation, timeout handling and report validation. Proprietary writes require a revision-scoped allowlist and documented semantics.
- Investigate Extension Unit 0x25 through supported topology/KS access. Never assume a vendor extension maps to a particular effect.
- Add an optional capture APO or virtual microphone only if required for system-wide effects; preserve raw/bypass behavior.
- Consider an AVStream/WDK physical driver only after a demonstrated class-driver limitation, a safe lab setup, and a feasible signing and servicing path.
- No Secure Boot or Memory Integrity disablement, firmware flashing, or replacement of the USB composite parent for normal operation.

Suggested implementation: C++20 native core and stable C ABI; C# / WPF desktop UI; CMake/MSVC; Windows SDK/WDK as needed. RNNoise, DeepFilterNet or WebRTC processing may be evaluated, subject to dependency license and performance checks.

## Development roadmap

| Phase | Deliverable | Exit criteria |
| --- | --- | --- |
| 0 | Hardware evidence | Descriptor baseline recorded; unresolved chipset and format questions tracked |
| 1 / v0.1 | Portable diagnostics | USB/HID discovery, topology inspector, format probe, passive listener, redacted JSON export |
| 2 / v0.2 | Standard hardware control | Verified capture/monitor/headphone controls where exposed; reversible changes; 24-bit investigation; hotplug recovery |
| 3 / v0.3 | Vendor protocol research | Reproducible report mappings, Extension Unit investigation, verified commands only, rollback tests |
| 4 / v1.0 | Hardware management app | Capability-driven UI, profiles, state synchronization, signed application packaging, offline use |
| 5 / v1.1 | Optional host audio enhancements | WASAPI DSP, parametric EQ, noise suppression, dynamics and diagnostics; benchmarked bypass |
| 6 / v1.2 | Windows-wide integration | Optional APO/virtual endpoint, app compatibility, signing, installation and clean rollback |
| 7 | Conditional driver research | Prove necessity first; WDK prototype, isochronous streaming/clock tests, Driver Verifier and certification plan |
| 8 / v2.0 | Universal platform | Device adapter SDK, additional microphones, multi-device management and optional SYS32 integration |

### First milestone: native diagnostics CLI (planned)

```powershell
mic32 probe --vidpid 37D3:0047 --json
mic32 topology
mic32 formats --query-only
mic32 formats --exclusive-test
mic32 hid listen --seconds 60
mic32 export
```

These are proposed commands, not yet available executables. Read-only discovery is the default; exclusive tests require explicit selection because they can interrupt active audio.

## Engineering requirements and validation

| ID | Requirement / proposed acceptance criterion |
| --- | --- |
| HW-01 | Enumerate target and its interfaces without replacing inbox drivers |
| HW-02 | Report hardware advertised/exposed/verified states separately |
| HW-03 | Query volume ranges, mute and per-channel controls; read back changes |
| HW-04 | Monitor HID safely; reject unknown write commands |
| HW-05 | Handle disconnect, suspend/resume, timeouts and concurrent applications |
| AUD-01 | Enumerate all advertised formats and test Windows support individually |
| AUD-02 | Verify real capture using exclusive-mode negotiation and captured sample analysis |
| AUD-03 | Maintain 32-bit floating-point internal DSP, with explicit sample conversion |
| DRV-01 | Use least privilege and preserve existing audio/HID bindings |
| DRV-02 | Any optional driver must support signing, Secure Boot, Memory Integrity and uninstall |
| SEC-01 | Offline hardware controls; no mandatory account or telemetry |
| SEC-02 | Redact device serials and machine-specific identifiers in exported diagnostics |
| PERF-01 | Hardware-only idle CPU below 1% and application RAM below 150 MB (targets) |
| PERF-02 | Hardware state convergence below 200 ms p95 (target) |
| PERF-03 | Added latency at most 10 ms for basic DSP and 40 ms for AI DSP (targets) |
| TEST-01 | Verify device controls on physical hardware, not solely mocks |
| TEST-02 | Test audio dropout, clipping, rate switching, reconnect and clean rollback |
| TEST-03 | Test common apps (Discord, OBS, browsers, games) without requiring driver changes |

All performance figures are proposed targets, not measured results. Default voice/streaming processing should target 48 kHz, with high-rate capture available if validated.

## Safety, privacy and contributions

This is independent interoperability research, not an official DIGIMORE or JinAudio project. Use read-only tools first. Do not post personal device serial numbers, raw audio, credentials or machine-specific identifiers in public issues. Hardware command research should record revision, report ID, known semantics, evidence and recovery procedure. Do not distribute manufacturer firmware or proprietary SDKs without permission.

Bug reports, reproducible descriptor findings, hardware observations and feature requests are welcome through [GitHub Issues](https://github.com/Anshul-sys32/DIGIMORE-D-530/issues). Source contributions and redistribution beyond the license grant require maintainer permission.

## References

- [Microsoft USB Audio class system driver (Usbaudio.sys)](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/usb-audio-class-system-driver--usbaudio-sys-)
- [Windows Core Audio APIs](https://learn.microsoft.com/en-us/windows/win32/coreaudio/core-audio-apis-in-windows-vista)
- [Windows HID architecture](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/)
- [HIDAPI](https://github.com/libusb/hidapi)
- [USB Device Tree Viewer](https://www.uwe-sieber.de/usbtreeview_e.html)
- [hidapitester](https://github.com/todbot/hidapitester)

Primary device evidence: USB Device Tree Viewer report for D-530 revision 0001 and Windows PnP/audio endpoint enumeration. The technical summaries above exclude device-specific serials and instance paths.

## License

Copyright © 2026 Anshul-sys32. All rights reserved except for the express permissions in the [Proprietary Freeware License](LICENSE).

Free to use for everyone, including commercial users. Proprietary source rights remain with the owner. Third-party components retain their own licenses. DIGIMORE and JinAudio are names of their respective owners; no affiliation or endorsement is implied.

## Phase 2 diagnostic preview (v0.2.0)

Read-only commands: `mic32 hardware status --all`, `mic32 hardware watch --interval 250 --seconds 120`, `mic32 topology --graph`, `mic32 extension probe`. These output per-node/channel values, mute readbacks (null when unavailable), neighboring topology IDs and scalar device-specific property readback where exposed. Watch polls and emits snapshots only on changes, including the initial baseline. Node IDs are local to the adapter, not physical knob identities. No setters, proprietary writes or audio stream capture are enabled in this preview. Default export redacts container IDs; matching uses internal identity.

## v0.3.0 experimental native control and capture

Commands: `mic32 hardware mic volume -6`, `mic32 hardware monitor volume -12`, `mic32 hardware headphones volume -18`, each domain also supports `mute on/off` and `status`. Headphone balance accepts -100..100 and attenuates the opposite channel relative to the louder current channel; zero equalizes both. Volume sets both headphone channels. `mic32 hardware verify-isolation` temporarily attenuates and mutes each domain (skips minimum/already-muted cases), checks other domains and restores the target baseline. Keep headphones off your ears during testing, avoid simultaneous knob/software changes. Graph matching uses subtype and connectivity, not fixed node IDs; ambiguous or unavailable controls fail closed. Writes are verified by readback, rollback targets only the changed domain; firmware coupling or disconnect can prevent verified rollback and is reported. Physical knob positions remain unknown.

`mic32 capture --rate 192000 --bits 24 --exclusive --seconds 10 --out test.wav` explicitly records local mono packed PCM using WASAPI exclusive mode (16/24 bit, 44.1/48/96/192 kHz, up to 60 s). Close other mic applications first. No existing output file is overwritten. `mic32 analyze --input test.wav` reports peak, RMS, clipping and low-bit activity; these do not establish ADC ENOB. Keep recordings private. Device-specific writes and adapter-level KS exploration remain deferred; no proprietary commands or driver replacement.

## v0.4.0 — Native Studio preview

Launch `mic32-studio.exe` from the portable ZIP. Four independent sliders (capture, direct monitor, left/right headphones) and three domain mutes use the same verified native topology control engine as the CLI. Changes are applied on slider release; a background worker polls hardware and rediscovers the connected device. The endpoint peak meter does not open an audio stream; it can be idle when no other application captures audio. Save profile stores one explicit local snapshot in %LOCALAPPDATA%\\MIC-32\\profile.txt; load requires confirmation and verifies the profile, with best-effort rollback. No profile is automatically applied on startup or reconnect. Knob positions remain unknown. Remove headphones before loading a profile that might raise output levels.

New research command: `mic32 extension ks-probe` attempts adapter-level IKsControl activation and a standard read-only KS topology node list. It reports failure if the adapter or property is inaccessible. No vendor property writes, onboard noise reduction configuration, HID protocol discovery or custom driver are included. v0.3.0 hardware controls and exclusive capture were validated on the reference D-530: six isolation tests passed and 10-second packed 24-bit/192 kHz capture completed without reported discontinuities; ADC effective precision remains unverified.

## v0.5.0 — Firmware discovery preview

Reference hardware observation: microphone touch toggles firmware mute (red LED), hold toggles noise suppression; lighting touch cycles lighting mode, hold toggles lighting. Noise suppression was initially ON in the reference touch test. USB Audio Class mute silences capture but does not change the red indicator. A 120-second topology watch and passive HID listener saw no changes/reports during the touch tests. This does not establish the internal circuit or proprietary protocol.

New commands: `mic32 extension properties` queries filter property sets and the single device-specific KS node using standard BASICSUPPORT and GET requests; raw bytes and HRESULTs are printed, without guessing semantics. `mic32 hid input-probe` explicitly requests current input reports 0x10 and 0x11 only after validating the live HID parser and collection. Some HID firmware does not support GET_INPUT_REPORT and may fail or stop responding; invoke once per physical state, not continuously. If a command hangs, terminate it and reconnect the microphone if necessary. No arbitrary HID output/feature writes, KS SET, firmware flash or direct vendor USB transfers. Existing Studio and CLI controls remain independent; firmware mute/LED/suppression states remain unknown. Compare outputs with one physical control changed at a time; avoid using sensitive speech for audio tests.
