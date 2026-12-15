#include "hardware_control.hpp"
#include "uac_probe.hpp"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <ks.h>
#include <ksmedia.h>
#include <iomanip>
#include <cstring>
#include <devicetopology.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <sstream>
using Microsoft::WRL::ComPtr;
namespace mic32::uac {
namespace {
void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) { std::ostringstream s; s << what << " (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ")"; throw std::runtime_error(s.str()); }
}
constexpr const char* volume_guid = "{3A5ACC00-C557-11D0-8A2B-00A0C9255AC1}";
constexpr const char* mute_guid = "{02B223C0-C557-11D0-8A2B-00A0C9255AC1}";
constexpr const char* adc_guid = "{4D837FE0-C555-11D0-8A2B-00A0C9255AC1}";
constexpr const char* dac_guid = "{507AE360-C554-11D0-8A2B-00A0C9255AC1}";
constexpr const char* specific_guid = "{941C7AC0-C559-11D0-8A2B-00A0C9255AC1}";
constexpr const char* mix_guid = "{E573ADC0-C555-11D0-8A2B-00A0C9255AC1}";
constexpr const char* sum_guid = "{DA441A60-C556-11D0-8A2B-00A0C9255AC1}";
struct Domain {
    const char* name = "";
    ComPtr<IAudioVolumeLevel> volume;
    ComPtr<IAudioMute> mute;
    unsigned channels = 0;
};
struct Channel { float value=0, lo=0, hi=0, step=0; };
struct State { std::vector<Channel> levels; bool muted=false; };
using Domains = std::array<Domain,3>;
using Snapshot = std::array<State,3>;
std::wstring widen(const std::string& s) {
    int n=MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),nullptr,0);
    if(n<=0) throw std::runtime_error("Invalid endpoint identity");
    std::wstring w(n,L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),w.data(),n); return w;
}
Domains discover(const std::string& cid, ComPtr<IMMDevice>* capture_device=nullptr) {
    auto reports=probe_audio_endpoints(cid,false,false,false);
    const AudioEndpointReport* ep=nullptr;
    for (auto& e:reports) if(e.flow=="Capture" && e.state=="ACTIVE") {
        if(ep) throw std::runtime_error("Ambiguous capture endpoint"); ep=&e;
    }
    if(!ep || !ep->hw_volume || !ep->hw_mute) throw std::runtime_error("Verified hardware capture endpoint unavailable");
    const auto& nodes=ep->topology_nodes;
    auto by_id=[&](uint32_t id)->const TopologyNodeInfo* {
        for(auto& n:nodes) if(n.id==id) return &n; return nullptr;
    };
    auto neighbor=[&](const std::vector<uint32_t>& ids,const char* guid)->const TopologyNodeInfo* {
        if(ids.size()!=1) return nullptr; auto n=by_id(ids.front());
        return n && n->sub_type_guid==guid ? n : nullptr;
    };
    ComPtr<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&enumerator)),"Enumerator");
    ComPtr<IMMDevice> device;
    check(enumerator->GetDevice(widen(ep->endpoint_id).c_str(),&device),"GetDevice");
    if(capture_device) *capture_device=device;
    ComPtr<IDeviceTopology> topo, hw;
    ComPtr<IConnector> connector, peer;
    ComPtr<IPart> root;
    check(device->Activate(__uuidof(IDeviceTopology),CLSCTX_ALL,nullptr,&topo),"Topology");
    check(topo->GetConnector(0,&connector),"Connector");
    check(connector->GetConnectedTo(&peer),"ConnectedTo");
    check(peer.As(&root),"Root part");
    check(root->GetTopologyObject(&hw),"Adapter topology");
    Domains domains{};
    const char* names[]={"mic","monitor","headphones"};
    const char* downstream[]={specific_guid,mix_guid,dac_guid};
    const char* upstream[]={adc_guid,adc_guid,sum_guid};
    unsigned expected[]={1,1,2};
    std::array<uint32_t,3> volume_ids{}, mute_ids{}, source_ids{};
    for(unsigned i=0;i<3;++i) {
        const TopologyNodeInfo* v=nullptr; const TopologyNodeInfo* m=nullptr;
        for(auto& n:nodes) {
            if(n.sub_type_guid!=volume_guid || !n.has_volume_level || !neighbor(n.outgoing,downstream[i])) continue;
            auto candidate=neighbor(n.incoming,mute_guid);
            if(!candidate || !candidate->has_mute || !neighbor(candidate->incoming,upstream[i])) continue;
            if(v) throw std::runtime_error("Ambiguous volume path");
            v=&n; m=candidate;
        }
        if(!v || !m) throw std::runtime_error("D-530 topology signature mismatch; refusing writes");
        volume_ids[i]=v->id; mute_ids[i]=m->id; source_ids[i]=m->incoming.front();
        ComPtr<IPart> vp,mp;
        check(hw->GetPartById(v->id,&vp),"Volume part");
        check(hw->GetPartById(m->id,&mp),"Mute part");
        GUID vg{},mg{}; wchar_t vs[64]{},ms[64]{};
        check(vp->GetSubType(&vg),"Volume subtype"); check(mp->GetSubType(&mg),"Mute subtype");
        StringFromGUID2(vg,vs,64); StringFromGUID2(mg,ms,64);
        if(wide_to_utf8(vs)!=volume_guid || wide_to_utf8(ms)!=mute_guid) throw std::runtime_error("Topology changed");
        auto& d=domains[i]; d.name=names[i];
        check(vp->Activate(CLSCTX_ALL,__uuidof(IAudioVolumeLevel),&d.volume),"Volume activation");
        check(mp->Activate(CLSCTX_ALL,__uuidof(IAudioMute),&d.mute),"Mute activation");
        UINT count=0; check(d.volume->GetChannelCount(&count),"Channel count");
        if(count!=expected[i]) throw std::runtime_error("Unexpected channel count");
        d.channels=count;
    }
    if(source_ids[0]!=source_ids[1]) throw std::runtime_error("Capture/monitor do not share expected ADC");
    for(unsigned i=0;i<3;++i) for(unsigned j=0;j<i;++j)
        if(volume_ids[i]==volume_ids[j] || mute_ids[i]==mute_ids[j]) throw std::runtime_error("Aliased control paths");
    return domains;
}
Snapshot read(const Domains& ds) {
    Snapshot s;
    for(unsigned i=0;i<3;++i) {
        BOOL mute=FALSE; check(ds[i].mute->GetMute(&mute),"Read mute"); s[i].muted=mute!=FALSE;
        for(unsigned c=0;c<ds[i].channels;++c) {
            Channel v; check(ds[i].volume->GetLevel(c,&v.value),"Read level");
            check(ds[i].volume->GetLevelRange(c,&v.lo,&v.hi,&v.step),"Read range");
            if(!std::isfinite(v.value)||!std::isfinite(v.lo)||!std::isfinite(v.hi)||!std::isfinite(v.step)||v.step<=0||v.lo>v.hi)
                throw std::runtime_error("Invalid hardware range");
            s[i].levels.push_back(v);
        }
    }
    return s;
}
bool equal(const State& a,const State& b) {
    if(a.muted!=b.muted||a.levels.size()!=b.levels.size()) return false;
    for(size_t i=0;i<a.levels.size();++i) if(std::abs(a.levels[i].value-b.levels[i].value)>0.001f) return false;
    return true;
}
void print(const Domains& ds,const Snapshot& s) {
    for(unsigned i=0;i<3;++i) {
        std::cout<<ds[i].name<<" mute="<<(s[i].muted?"on":"off");
        for(unsigned c=0;c<ds[i].channels;++c) { const auto& v=s[i].levels[c]; std::cout<<" ch"<<c<<"="<<v.value<<" dB ["<<v.lo<<","<<v.hi<<"; step "<<v.step<<"]"; }
        std::cout<<"\n";
    }
}
float quantize(const Channel& c,float x) {
    if(!std::isfinite(x)||x<c.lo||x>c.hi) throw std::invalid_argument("Volume outside reported hardware range");
    return std::clamp(c.lo+std::round((x-c.lo)/c.step)*c.step,c.lo,c.hi);
}
void write(const Domain& d,const State& from,const State& to) {
    for(unsigned c=0;c<d.channels;++c)
        if(std::abs(from.levels[c].value-to.levels[c].value)>0.001f)
            check(d.volume->SetLevel(c,to.levels[c].value,nullptr),"Set volume");
    if(from.muted!=to.muted) check(d.mute->SetMute(to.muted?TRUE:FALSE,nullptr),"Set mute");
}
void restore_target(const Domains& ds,unsigned index,const Snapshot& before) {
    // Restore only the explicitly targeted domain; never silently write another domain.
    auto now=read(ds);
    write(ds[index],now[index],before[index]);
    auto after=read(ds);
    for(unsigned i=0;i<3;++i) if(!equal(before[i],after[i]))
        throw std::runtime_error("Rollback not fully verified; inspect all hardware states manually");
}
void apply(const Domains& ds,unsigned index,const Snapshot& before,const State& target,bool temporary) {
    try {
        write(ds[index],before[index],target);
        auto after=read(ds);
        if(!equal(after[index],target)) throw std::runtime_error("Target readback mismatch");
        for(unsigned i=0;i<3;++i) if(i!=index&&!equal(before[i],after[i]))
            throw std::runtime_error("Cross-domain change detected");
    } catch(...) {
        try { restore_target(ds,index,before); }
        catch(const std::exception& e) { throw std::runtime_error(std::string("Write failed and rollback unverified: ")+e.what()); }
        throw;
    }
    if(temporary) restore_target(ds,index,before);
}
float parse_float(const std::string& s) {
    size_t n=0; float v=std::stof(s,&n);
    if(n!=s.size()||!std::isfinite(v)) throw std::invalid_argument("Invalid numeric value");
    return v;
}
}
namespace {
UiState to_ui(const Snapshot& s, IMMDevice* endpoint) {
    UiState result;
    unsigned k=0;
    for(unsigned i=0;i<3;++i) {
        result.muted[i]=s[i].muted;
        for(const auto& v:s[i].levels) result.channels[k++]={v.value,v.lo,v.hi,v.step};
    }
    if(endpoint) {
        ComPtr<IAudioMeterInformation> meter;
        float p=0;
        if(SUCCEEDED(endpoint->Activate(__uuidof(IAudioMeterInformation),CLSCTX_ALL,nullptr,&meter)) &&
           meter && SUCCEEDED(meter->GetPeakValue(&p)) && std::isfinite(p))
            result.peak=std::clamp(p,0.0f,1.0f);
    }
    return result;
}
}
UiState read_ui_state(const std::string& container) {
    ComPtr<IMMDevice> ep; auto ds=discover(container,&ep); return to_ui(read(ds),ep.Get());
}
UiState set_ui_channel(const std::string& container,unsigned ch,float value) {
    if(ch>=4) throw std::invalid_argument("Invalid channel");
    ComPtr<IMMDevice> ep; auto ds=discover(container,&ep); auto before=read(ds);
    unsigned index=std::min(ch,2U), local=ch==3?1:0;
    auto target=before[index]; target.levels[local].value=quantize(target.levels[local],value);
    apply(ds,index,before,target,false); return to_ui(read(ds),ep.Get());
}
UiState set_ui_mute(const std::string& container,unsigned index,bool muted) {
    if(index>=3) throw std::invalid_argument("Invalid domain");
    ComPtr<IMMDevice> ep; auto ds=discover(container,&ep); auto before=read(ds);
    auto target=before[index]; target.muted=muted;
    apply(ds,index,before,target,false); return to_ui(read(ds),ep.Get());
}
UiState apply_ui_profile(const std::string& container,const UiState& profile) {
    ComPtr<IMMDevice> ep; auto ds=discover(container,&ep); auto before=read(ds), desired=before;
    unsigned k=0;
    for(unsigned i=0;i<3;++i) {
        desired[i].muted=profile.muted[i];
        for(auto& v:desired[i].levels) { v.value=quantize(v,profile.channels[k++].value); }
    }
    unsigned applied=0;
    try {
        for(unsigned i=0;i<3;++i) { auto current=read(ds); apply(ds,i,current,desired[i],false); ++applied; }
        auto after=read(ds);
        for(unsigned i=0;i<3;++i) if(!equal(after[i],desired[i])) throw std::runtime_error("Profile final readback mismatch");
        return to_ui(after,ep.Get());
    } catch(...) {
        // Only previously applied domains are restored. A failed apply already attempts its own rollback.
        try {
            while(applied) { --applied; auto current=read(ds); apply(ds,applied,current,before[applied],false); }
            auto after=read(ds);
            for(unsigned i=0;i<3;++i) if(!equal(before[i],after[i])) throw std::runtime_error("Profile baseline differs");
        } catch(...) { throw std::runtime_error("Profile failed; rollback unverified, inspect controls manually"); }
        throw;
    }
}
void probe_ks_adapter(const std::string& container, bool extension_details) {
    ComPtr<IMMDevice> ep; auto domains=discover(container,&ep);
    ComPtr<IDeviceTopology> topo; ComPtr<IConnector> connector;
    check(ep->Activate(__uuidof(IDeviceTopology),CLSCTX_ALL,nullptr,&topo),"Endpoint topology");
    check(topo->GetConnector(0,&connector),"Endpoint connector");
    LPWSTR adapter_id=nullptr;
    check(connector->GetDeviceIdConnectedTo(&adapter_id),"Adapter identity");
    struct Free { LPWSTR p; ~Free(){CoTaskMemFree(p);} } free_id{adapter_id};
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> adapter;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&en)),"Enumerator");
    check(en->GetDevice(adapter_id,&adapter),"Adapter device");
    ComPtr<IKsControl> ks;
    check(adapter->Activate(__uuidof(IKsControl),CLSCTX_ALL,nullptr,&ks),"Adapter IKsControl");
    // Standard, read-only filter property. No vendor requests or SET operations.
    KSPROPERTY p{}; p.Set=KSPROPSETID_Topology; p.Id=KSPROPERTY_TOPOLOGY_NODES; p.Flags=KSPROPERTY_TYPE_GET;
    std::vector<uint8_t> bytes(65536); ULONG got=0;
    check(ks->KsProperty(&p,sizeof(p),bytes.data(),static_cast<ULONG>(bytes.size()),&got),"KS topology nodes GET");
    if(got<sizeof(KSMULTIPLE_ITEM)||got>bytes.size()) throw std::runtime_error("Invalid KS node response");
    auto* header=reinterpret_cast<const KSMULTIPLE_ITEM*>(bytes.data());
    if(header->Size>got || header->Size<sizeof(KSMULTIPLE_ITEM) || header->Count>(header->Size-sizeof(KSMULTIPLE_ITEM))/sizeof(GUID))
        throw std::runtime_error("Invalid KS topology list");
    std::cout<<"Adapter IKsControl accessible; "<<header->Count<<" KS nodes.\n";
    std::vector<ULONG> extension_nodes;
    for(ULONG i=0;i<header->Count;++i) {
        GUID g{}; std::memcpy(&g,bytes.data()+sizeof(KSMULTIPLE_ITEM)+i*sizeof(GUID),sizeof(g));
        wchar_t guid[64]{}; StringFromGUID2(g,guid,64);
        std::cout<<"KS node "<<i<<" "<<wide_to_utf8(guid)<<"\n";
        if(wide_to_utf8(guid)==specific_guid) extension_nodes.push_back(i);
    }
    if(!extension_details) {
        std::cout<<"Read-only standard topology query complete. Vendor extension access not established.\n";
        return;
    }
    if(extension_nodes.size()!=1) throw std::runtime_error("Expected one device-specific KS node");
    const ULONG node=extension_nodes.front();
    auto request=[&](const char* name,KSPROPERTY* property,ULONG property_size,ULONG size) {
        std::vector<uint8_t> data(size);
        ULONG returned=0;
        const HRESULT hr=ks->KsProperty(property,property_size,size?data.data():nullptr,size,&returned);
        std::cout<<name<<" hr=0x"<<std::hex<<std::setw(8)<<std::setfill('0')<<static_cast<unsigned long>(hr)
            <<std::dec<<std::setfill(' ')<<" bytes="<<returned;
        if(SUCCEEDED(hr)&&returned<=size) {
            data.resize(returned);
            std::cout<<" data="<<hex_bytes(data.data(),data.size())<<"\n";
            return std::optional<std::vector<uint8_t>>(std::move(data));
        }
        std::cout<<"\n"; return std::optional<std::vector<uint8_t>>{};
    };
    std::cout<<"Device-specific KS node="<<node<<"\n";
    KSPROPERTY sets{}; sets.Set=GUID_NULL; sets.Id=0; sets.Flags=KSPROPERTY_TYPE_SETSUPPORT;
    auto set_list=request("filter SETSUPPORT",&sets,sizeof(sets),4096);
    if(set_list && set_list->size()%sizeof(GUID)==0) {
        for(size_t pos=0;pos<set_list->size();pos+=sizeof(GUID)) {
            GUID g{}; std::memcpy(&g,set_list->data()+pos,sizeof(g));
            wchar_t w[64]{}; StringFromGUID2(g,w,64); std::cout<<"Property set "<<wide_to_utf8(w)<<"\n";
        }
    }
    // Query only the documented device-specific property on the identified node.
    // No arbitrary property IDs, SET operations, USB vendor commands or HID writes.
    KSNODEPROPERTY q{}; q.Property.Set=KSPROPSETID_Audio; q.Property.Id=KSPROPERTY_AUDIO_DEV_SPECIFIC;
    q.NodeId=node; q.Reserved=0;
    q.Property.Flags=KSPROPERTY_TYPE_BASICSUPPORT|KSPROPERTY_TYPE_TOPOLOGY;
    auto basic=request("DEV_SPECIFIC BASICSUPPORT flags",&q.Property,sizeof(q),sizeof(ULONG));
    auto detail=request("DEV_SPECIFIC BASICSUPPORT description",&q.Property,sizeof(q),4096);
    ULONG access=0;
    if(basic && basic->size()>=sizeof(access)) std::memcpy(&access,basic->data(),sizeof(access));
    else if(detail&&detail->size()>=sizeof(access)) std::memcpy(&access,detail->data(),sizeof(access));
    std::cout<<"Advertised GET="<<((access&KSPROPERTY_TYPE_GET)?"yes":"not confirmed")
        <<" SET="<<((access&KSPROPERTY_TYPE_SET)?"yes (not attempted)":"not confirmed")<<"\n";
    q.Property.Flags=KSPROPERTY_TYPE_GET|KSPROPERTY_TYPE_TOPOLOGY;
    // A failed support query is not definitive; try one bounded documented GET.
    auto current=request("DEV_SPECIFIC GET",&q.Property,sizeof(q),4096);
    if(!current || current->empty()) {
        // Some handlers accept only the exact scalar size.
        current=request("DEV_SPECIFIC GET scalar",&q.Property,sizeof(q),sizeof(ULONG));
    }
    if(current && !current->empty()) std::cout<<"Raw value obtained; semantics unknown. Compare against physical states.\n";
    else std::cout<<"No confirmed readable extension value via this property.\n";
    std::cout<<"No write operations attempted.\n";
}
int hardware_command(const std::string& container,const std::vector<std::string>& args) {
    if(container.empty()) throw std::runtime_error("Device identity unavailable");
    auto ds=discover(container);
    auto before=read(ds);
    if(args.size()==1 && args[0]=="verify-isolation") {
        for(unsigned i=0;i<3;++i) {
            auto baseline=read(ds); auto target=baseline[i]; bool changed=false;
            // Attenuation only, to avoid unexpected increases in headphone loudness.
            for(auto& c:target.levels) {
                float v=quantize(c,std::max(c.lo,c.value-3.0f));
                changed|=std::abs(v-c.value)>0.001f; c.value=v;
            }
            if(changed) { apply(ds,i,baseline,target,true); std::cout<<ds[i].name<<" volume isolation PASS\n"; }
            else std::cout<<ds[i].name<<" volume isolation SKIPPED (already at minimum)\n";
            baseline=read(ds); target=baseline[i];
            if(!target.muted) { target.muted=true; apply(ds,i,baseline,target,true); std::cout<<ds[i].name<<" mute isolation PASS\n"; }
            else std::cout<<ds[i].name<<" mute isolation SKIPPED (already muted)\n";
        }
        auto after=read(ds);
        for(unsigned i=0;i<3;++i) if(!equal(before[i],after[i])) throw std::runtime_error("Final baseline changed");
        std::cout<<"Baseline restored; readback verified.\n"; print(ds,after); return 0;
    }
    if(args.size()<2) throw std::invalid_argument("Expected hardware DOMAIN status|volume|mute|balance");
    unsigned i=3; for(unsigned k=0;k<3;++k) if(args[0]==ds[k].name) i=k;
    if(i==3) throw std::invalid_argument("Unknown hardware domain");
    if(args.size()==2&&args[1]=="status") { print(ds,before); return 0; }
    if(args.size()!=3) throw std::invalid_argument("Expected exactly one control value");
    auto target=before[i];
    if(args[1]=="volume") {
        float v=parse_float(args[2]); for(auto& c:target.levels) c.value=quantize(c,v);
    } else if(args[1]=="mute") {
        if(args[2]!="on"&&args[2]!="off") throw std::invalid_argument("Mute must be on or off");
        target.muted=args[2]=="on";
    } else if(args[1]=="balance"&&i==2) {
        float b=parse_float(args[2]); if(b < -100 || b > 100) throw std::invalid_argument("Balance -100..100");
        const float base=std::max(target.levels[0].value,target.levels[1].value);
        for(unsigned c=0;c<2;++c) {
            auto& ch=target.levels[c]; float amount=c==0?std::max(b,0.0f):std::max(-b,0.0f);
            float top=std::clamp(base,ch.lo,ch.hi);
            ch.value=quantize(ch,top+(ch.lo-top)*amount/100.0f);
        }
    } else throw std::invalid_argument("Unsupported hardware operation");
    apply(ds,i,before,target,false); print(ds,read(ds)); return 0;
}
}
