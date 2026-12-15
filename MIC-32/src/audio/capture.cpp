#include "capture.hpp"
#include "uac_probe.hpp"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <cmath>
#include <cstring>
#include <array>
using Microsoft::WRL::ComPtr;
namespace mic32::audio {
namespace {
void check(HRESULT hr,const char* what) {
    if(FAILED(hr)) { std::ostringstream s; s<<what<<" (HRESULT 0x"<<std::hex<<static_cast<unsigned long>(hr)<<")"; throw std::runtime_error(s.str()); }
}
void u16(std::ostream& o,uint16_t n) { char b[]={static_cast<char>(n),static_cast<char>(n>>8)}; o.write(b,2); }
void u32(std::ostream& o,uint32_t n) { u16(o,static_cast<uint16_t>(n)); u16(o,static_cast<uint16_t>(n>>16)); }
uint16_t r16(std::istream& i) { unsigned char b[2]{}; if(!i.read(reinterpret_cast<char*>(b),2)) throw std::runtime_error("Truncated WAV"); return static_cast<uint16_t>(b[0]|(b[1]<<8)); }
uint32_t r32(std::istream& i) { uint32_t lo=r16(i),hi=r16(i); return lo|(hi<<16); }
void tag(std::ostream& o,const char* t) { o.write(t,4); }
std::string rtag(std::istream& i) { char b[4]{}; if(!i.read(b,4)) throw std::runtime_error("Truncated WAV"); return std::string(b,4); }
void save(const std::string& path,unsigned rate,unsigned bits,const std::vector<uint8_t>& data) {
    if(std::filesystem::exists(path)) throw std::runtime_error("Output already exists; choose a new path");
    std::ofstream o(path,std::ios::binary);
    if(!o) throw std::runtime_error("Cannot create WAV");
    const uint32_t n=static_cast<uint32_t>(data.size());
    tag(o,"RIFF"); u32(o,60+n+(n&1)); tag(o,"WAVE");
    tag(o,"fmt "); u32(o,40); u16(o,0xfffe); u16(o,1); u32(o,rate); u32(o,rate*(bits/8));
    u16(o,static_cast<uint16_t>(bits/8)); u16(o,static_cast<uint16_t>(bits)); u16(o,22);
    u16(o,static_cast<uint16_t>(bits)); u32(o,SPEAKER_FRONT_CENTER);
    const unsigned char guid[]={1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113};
    o.write(reinterpret_cast<const char*>(guid),16);
    tag(o,"data"); u32(o,n); o.write(reinterpret_cast<const char*>(data.data()),n); if(n&1) o.put(0);
    o.close(); if(!o) throw std::runtime_error("WAV write failed");
}
}
void capture(const std::string& cid,unsigned rate,unsigned bits,unsigned seconds,const std::string& path) {
    if(cid.empty() || (rate!=44100&&rate!=48000&&rate!=96000&&rate!=192000) ||
       (bits!=16&&bits!=24)||seconds==0||seconds>60||path.empty())
        throw std::invalid_argument("Capture requires supported rate, 16/24 bits, 1..60 seconds and output path");
    if(std::filesystem::exists(path)) throw std::runtime_error("Output already exists");
    auto eps=uac::probe_audio_endpoints(cid,false,false,false);
    std::string id; for(auto& e:eps) if(e.flow=="Capture"&&e.state=="ACTIVE") {
        if(!id.empty()) throw std::runtime_error("Ambiguous capture endpoint"); id=e.endpoint_id;
    }
    if(id.empty()) throw std::runtime_error("D-530 capture endpoint unavailable");
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,id.data(),static_cast<int>(id.size()),nullptr,0);
    if(n<=0) throw std::runtime_error("Invalid endpoint ID");
    std::wstring wid(n,L'\0'); MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,id.data(),static_cast<int>(id.size()),wid.data(),n);
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioClient> client; ComPtr<IAudioCaptureClient> cap;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&en)),"Enumerator");
    check(en->GetDevice(wid.c_str(),&dev),"Capture device");
    check(dev->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,&client),"Audio client");
    WAVEFORMATEXTENSIBLE fmt{};
    fmt.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE; fmt.Format.nChannels=1; fmt.Format.nSamplesPerSec=rate;
    fmt.Format.wBitsPerSample=static_cast<WORD>(bits); fmt.Format.nBlockAlign=static_cast<WORD>(bits/8);
    fmt.Format.nAvgBytesPerSec=rate*fmt.Format.nBlockAlign; fmt.Format.cbSize=22;
    fmt.Samples.wValidBitsPerSample=static_cast<WORD>(bits); fmt.dwChannelMask=SPEAKER_FRONT_CENTER;
    fmt.SubFormat=KSDATAFORMAT_SUBTYPE_PCM;
    check(client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE,&fmt.Format,nullptr),"Exclusive format");
    check(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE,0,1000000,0,&fmt.Format,nullptr),"Exclusive initialize");
    check(client->GetService(IID_PPV_ARGS(&cap)),"Capture service");
    const size_t goal=static_cast<size_t>(rate)*seconds*(bits/8);
    std::vector<uint8_t> data; data.reserve(goal);
    unsigned discontinuities=0,silent_packets=0,timestamp_errors=0;
    std::cout<<"Recording "<<seconds<<" seconds of explicit local microphone audio...\n"<<std::flush;
    check(client->Start(),"Start");
    struct Stop { IAudioClient* p; ~Stop(){if(p)p->Stop();} } stop{client.Get()};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(seconds+5);
    while(data.size()<goal) {
        if(std::chrono::steady_clock::now()>deadline) throw std::runtime_error("Capture timed out; no WAV published");
        UINT32 frames=0; BYTE* p=nullptr; DWORD flags=0;
        HRESULT hr=cap->GetBuffer(&p,&frames,&flags,nullptr,nullptr);
        if(hr==AUDCLNT_S_BUFFER_EMPTY) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        check(hr,"GetBuffer");
        const size_t take=std::min(goal-data.size(),static_cast<size_t>(frames)*(bits/8));
        if(flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++discontinuities;
        if(flags&AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) ++timestamp_errors;
        if(flags&AUDCLNT_BUFFERFLAGS_SILENT) { ++silent_packets; data.insert(data.end(),take,0); }
        else if(p) data.insert(data.end(),p,p+take);
        else { cap->ReleaseBuffer(frames); throw std::runtime_error("Missing packet data"); }
        check(cap->ReleaseBuffer(frames),"ReleaseBuffer");
        if(!frames) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    check(client->Stop(),"Stop"); stop.p=nullptr;
    save(path,rate,bits,data);
    std::cout<<"WAV saved: "<<path<<" ("<<data.size()<<" bytes of PCM); discontinuities="<<discontinuities
             <<" silentPackets="<<silent_packets<<" timestampErrors="<<timestamp_errors<<"\n";
}
void analyze(const std::string& path) {
    std::ifstream i(path,std::ios::binary); if(!i) throw std::runtime_error("Cannot open WAV");
    const auto length=std::filesystem::file_size(path);
    if(rtag(i)!="RIFF") throw std::runtime_error("Not RIFF");
    const uint64_t end=8ULL+r32(i);
    if(end>length||end<12||rtag(i)!="WAVE") throw std::runtime_error("Invalid WAV size");
    unsigned rate=0,bits=0,channels=0,align=0; bool pcm=false,have_fmt=false;
    uint64_t data_pos=0; uint32_t data_len=0;
    while(static_cast<uint64_t>(i.tellg())+8<=end) {
        auto t=rtag(i); uint32_t n=r32(i); const auto start=static_cast<uint64_t>(i.tellg());
        const uint64_t next=start+n+(n&1U); if(next>end) throw std::runtime_error("Truncated chunk");
        if(t=="fmt "&&!have_fmt) {
            if(n<16) throw std::runtime_error("Invalid format chunk");
            auto format=r16(i); channels=r16(i); rate=r32(i); r32(i); align=r16(i); bits=r16(i);
            pcm=format==1;
            if(format==0xfffe && n>=40) {
                auto cb=r16(i); auto valid=r16(i); r32(i);
                std::array<unsigned char,16> guid{};
                i.read(reinterpret_cast<char*>(guid.data()),16);
                const std::array<unsigned char,16> expected={1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113};
                pcm=cb>=22&&valid==bits&&guid==expected;
            }
            have_fmt=true;
        } else if(t=="data"&&!data_pos) { data_pos=start; data_len=n; }
        i.seekg(static_cast<std::streamoff>(next)); if(!i) throw std::runtime_error("Invalid chunk offset");
    }
    if(!pcm||channels!=1||(bits!=16&&bits!=24)||align!=bits/8||rate==0||!data_pos||!data_len||data_len%align)
        throw std::runtime_error("Expected mono packed 16/24-bit PCM WAV");
    i.seekg(static_cast<std::streamoff>(data_pos));
    uint64_t count=data_len/align,nonzero=0,low_nonzero=0,clipped=0;
    uint32_t combined=0; double sumsq=0,peak=0; const double scale=bits==24?8388608.0:32768.0;
    for(uint64_t k=0;k<count;++k) {
        unsigned char b[3]{}; if(!i.read(reinterpret_cast<char*>(b),align)) throw std::runtime_error("Truncated samples");
        uint32_t raw=static_cast<uint32_t>(b[0])|(static_cast<uint32_t>(b[1])<<8);
        if(bits==24) raw|=static_cast<uint32_t>(b[2])<<16;
        int32_t v=static_cast<int32_t>(raw);
        if(raw&(1U<<(bits-1))) v-=static_cast<int32_t>(1U<<bits);
        if(v) { ++nonzero; if(raw&255U) ++low_nonzero; combined|=raw; }
        if(v==-scale||v==scale-1) ++clipped;
        double norm=v/scale; peak=std::max(peak,std::abs(norm)); sumsq+=norm*norm;
    }
    unsigned zeros=0; if(combined) while(zeros<bits&&(combined&(1U<<zeros))==0) ++zeros;
    auto db=[](double x){return x>0?20*std::log10(x):-INFINITY;};
    std::cout<<"Rate="<<rate<<" Hz bits="<<bits<<" samples="<<count<<" seconds="<<static_cast<double>(count)/rate
        <<"\nPeak="<<db(peak)<<" dBFS RMS="<<db(std::sqrt(sumsq/count))<<" dBFS clipped="<<clipped
        <<"\nNonzero samples="<<nonzero<<" nonzero low byte="<<low_nonzero;
    if(nonzero) std::cout<<" ("<<100.0*low_nonzero/nonzero<<"%) common zero low bits="<<zeros;
    else std::cout<<" (silent; precision indeterminate)";
    std::cout<<"\nLow-bit activity is not proof of ADC effective bit depth; noise, processing and dither can affect it.\n";
}
}
