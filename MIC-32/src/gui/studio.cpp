#include "hardware_control.hpp"
#include "usb_probe.hpp"
#include <commctrl.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <thread>
#include <memory>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <array>
using namespace mic32;
using mic32::uac::UiState;
namespace {
constexpr UINT done_msg=WM_APP+1;
constexpr int slider_id=100, mute_id=200, save_id=300, load_id=301, refresh_id=302;
enum class Op { poll, level, mute, save, load };
struct Result { UiState state; std::wstring error; std::wstring notice; std::string identity; };
struct Studio {
    HWND window{}, status{}, meter{}, meter_text{}, save{}, load{}, refresh{}, hint{};
    std::array<HWND,4> sliders{}, labels{}, values{};
    std::array<HWND,3> mutes{};
    UiState current{};
    std::string identity;
    std::thread worker;
    bool connected=false, busy=false, dragging=false, closing=false;
    HFONT font=nullptr;
};
Studio app;
std::wstring wide(const std::string& s) {
    if(s.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    if(n<=0) return L"Unknown error";
    std::wstring w(n,L'\0'); MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),w.data(),n); return w;
}
std::filesystem::path profile_path() {
    PWSTR p=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&p))) throw std::runtime_error("LocalAppData unavailable");
    struct Free{PWSTR p; ~Free(){CoTaskMemFree(p);}} free{p};
    auto dir=std::filesystem::path(p)/L"MIC-32";
    std::filesystem::create_directories(dir);
    return dir/L"profile.txt";
}
void save_profile(const UiState& state) {
    auto path=profile_path(); auto tmp=path; tmp+=L".tmp";
    std::ofstream f(tmp,std::ios::trunc); f.imbue(std::locale::classic());
    f<<"MIC32-D530-PROFILE-1\n"<<std::setprecision(9);
    for(auto& c:state.channels) f<<c.value<<"\n";
    for(bool b:state.muted) f<<(b?1:0)<<"\n";
    f.close(); if(!f) throw std::runtime_error("Profile save failed");
    if(!MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Profile replace failed");
}
UiState load_profile() {
    auto path=profile_path(); if(std::filesystem::file_size(path)>4096) throw std::runtime_error("Invalid profile size");
    std::ifstream f(path); f.imbue(std::locale::classic());
    std::string magic; std::getline(f,magic); if(magic!="MIC32-D530-PROFILE-1") throw std::runtime_error("Invalid profile");
    UiState s;
    for(auto& c:s.channels) if(!(f>>c.value)||!std::isfinite(c.value)) throw std::runtime_error("Invalid profile level");
    for(auto& b:s.muted) { int v=-1; if(!(f>>v)||(v!=0&&v!=1)) throw std::runtime_error("Invalid profile mute"); b=v==1; }
    std::string extra; if(f>>extra) throw std::runtime_error("Unexpected profile contents");
    return s;
}
std::wstring db(float v) { std::wostringstream o; o<<std::fixed<<std::setprecision(2)<<v<<L" dB"; return o.str(); }
int position(const uac::UiChannel& c) {
    if(c.maximum<=c.minimum) return 0;
    return static_cast<int>(std::lround(std::clamp((c.value-c.minimum)/(c.maximum-c.minimum),0.0f,1.0f)*1000));
}
void enabled() {
    const BOOL e=app.connected&&!app.busy&&!app.closing;
    for(auto h:app.sliders) EnableWindow(h,e);
    for(auto h:app.mutes) EnableWindow(h,e);
    EnableWindow(app.save,e); EnableWindow(app.load,e);
    EnableWindow(app.refresh,!app.busy&&!app.closing);
}
void show_state() {
    for(unsigned i=0;i<4;++i) {
        auto& c=app.current.channels[i];
        if(!app.dragging) SendMessageW(app.sliders[i],TBM_SETPOS,TRUE,position(c));
        std::wstring value=db(c.value)+L"  ["+db(c.minimum)+L" to "+db(c.maximum)+L"]";
        SetWindowTextW(app.values[i],value.c_str());
    }
    for(unsigned i=0;i<3;++i) SendMessageW(app.mutes[i],BM_SETCHECK,app.current.muted[i]?BST_CHECKED:BST_UNCHECKED,0);
    if(app.current.peak) {
        float p=*app.current.peak;
        SendMessageW(app.meter,PBM_SETPOS,static_cast<WPARAM>(std::lround(p*1000)),0);
        auto label=p>0?db(20*std::log10(p))+L"FS":L"No signal / inactive stream";
        SetWindowTextW(app.meter_text,label.c_str());
    } else {
        SendMessageW(app.meter,PBM_SETPOS,0,0);
        SetWindowTextW(app.meter_text,L"Meter unavailable");
    }
}
void launch(Op op,unsigned index=0,float value=0,bool muted=false) {
    if(app.busy||app.closing) return;
    if(app.worker.joinable()) app.worker.join();
    app.busy=true; enabled();
    if(op!=Op::poll) SetWindowTextW(app.status,L"Working...");
    auto window=app.window; auto expected=app.identity;
    app.worker=std::thread([window,expected,op,index,value,muted] {
        auto result=std::make_unique<Result>();
        try {
            ComScope com; if(FAILED(com.hr)) throw std::runtime_error("COM initialization failed");
            auto devices=usb::enumerate_usb_targets(0x37D3,0x0047,true);
            if(devices.size()!=1||devices[0].container_id.empty()) throw std::runtime_error("Connect exactly one DIGIMORE D-530");
            const auto& cid=devices[0].container_id;
            if(op!=Op::poll && cid!=expected) throw std::runtime_error("Device changed; refresh before applying controls");
            switch(op) {
            case Op::poll: result->state=uac::read_ui_state(cid); break;
            case Op::level: result->state=uac::set_ui_channel(cid,index,value); result->notice=L"Volume verified"; break;
            case Op::mute: result->state=uac::set_ui_mute(cid,index,muted); result->notice=L"Mute verified"; break;
            case Op::save: result->state=uac::read_ui_state(cid); save_profile(result->state); result->notice=L"Profile saved locally"; break;
            case Op::load: result->state=uac::apply_ui_profile(cid,load_profile()); result->notice=L"Profile applied and verified"; break;
            }
            result->identity=cid;
        } catch(const std::exception& e) { result->error=wide(e.what()); }
        catch(...) { result->error=L"Unexpected hardware error"; }
        if(PostMessageW(window,done_msg,0,reinterpret_cast<LPARAM>(result.get()))) result.release();
    });
}
HWND control(const wchar_t* cls,const wchar_t* caption,DWORD style,int id=0) {
    auto h=CreateWindowExW(0,cls,caption,WS_CHILD|WS_VISIBLE|style,0,0,0,0,app.window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);
    SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(app.font),TRUE); return h;
}
void layout(int width) {
    int right=std::max(500,width-32), span=right-16;
    MoveWindow(app.status,16,12,span,26,TRUE);
    for(int i=0;i<4;++i) {
        int y=52+i*65;
        MoveWindow(app.labels[i],16,y,160,22,TRUE);
        MoveWindow(app.values[i],180,y,span-164,22,TRUE);
        MoveWindow(app.sliders[i],16,y+23,span-115,32,TRUE);
        if(i<3) MoveWindow(app.mutes[i],right-105,y+23,105,28,TRUE);
    }
    MoveWindow(app.meter_text,16,319,span,22,TRUE);
    MoveWindow(app.meter,16,345,span,15,TRUE);
    MoveWindow(app.save,16,377,135,30,TRUE); MoveWindow(app.load,161,377,135,30,TRUE);
    MoveWindow(app.refresh,306,377,110,30,TRUE);
    MoveWindow(app.hint,16,421,span,47,TRUE);
}
LRESULT CALLBACK wnd(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: {
        app.window=w;
        app.font=static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        app.status=control(L"STATIC",L"Discovering DIGIMORE D-530...",SS_LEFT);
        const wchar_t* names[]={L"Microphone capture",L"Direct monitoring",L"Headphones left",L"Headphones right"};
        for(unsigned i=0;i<4;++i) {
            app.labels[i]=control(L"STATIC",names[i],SS_LEFT);
            app.values[i]=control(L"STATIC",L"Unavailable",SS_LEFT);
            app.sliders[i]=control(TRACKBAR_CLASSW,L"",TBS_HORZ|TBS_NOTICKS|WS_TABSTOP,slider_id+i);
            SendMessageW(app.sliders[i],TBM_SETRANGE,TRUE,MAKELPARAM(0,1000));
        }
        for(unsigned i=0;i<3;++i) app.mutes[i]=control(L"BUTTON",i==2?L"Mute both":L"Mute",BS_AUTOCHECKBOX|WS_TABSTOP,mute_id+i);
        app.meter_text=control(L"STATIC",L"Capture endpoint peak (no recording started)",SS_LEFT);
        app.meter=control(PROGRESS_CLASSW,L"",PBS_SMOOTH);
        SendMessageW(app.meter,PBM_SETRANGE32,0,1000);
        app.save=control(L"BUTTON",L"Save profile",BS_PUSHBUTTON|WS_TABSTOP,save_id);
        app.load=control(L"BUTTON",L"Load profile",BS_PUSHBUTTON|WS_TABSTOP,load_id);
        app.refresh=control(L"BUTTON",L"Refresh",BS_PUSHBUTTON|WS_TABSTOP,refresh_id);
        app.hint=control(L"STATIC",L"USB mute does not synchronize the red LED. Touch mute, noise suppression and lighting states are unknown.\nPhysical knobs are independent. Profile load affects all three USB audio domains.",SS_LEFT);
        enabled(); SetTimer(w,1,750,nullptr); launch(Op::poll); return 0;
    }
    case WM_SIZE: layout(LOWORD(lp)); return 0;
    case WM_GETMINMAXINFO: { auto p=reinterpret_cast<MINMAXINFO*>(lp); p->ptMinTrackSize={620,520}; return 0; }
    case WM_TIMER: if(wp==1&&!app.busy&&!app.dragging&&!app.closing) launch(Op::poll); return 0;
    case WM_HSCROLL: {
        if(!app.connected||app.busy) return 0;
        auto h=reinterpret_cast<HWND>(lp);
        unsigned i=0; for(;i<4;++i) if(app.sliders[i]==h) break;
        if(i>=4) return 0;
        auto code=LOWORD(wp);
        if(code==TB_THUMBTRACK) { app.dragging=true; return 0; }
        if(code==TB_ENDTRACK) {
            app.dragging=false;
            const auto& c=app.current.channels[i];
            auto p=static_cast<float>(SendMessageW(h,TBM_GETPOS,0,0))/1000.0f;
            launch(Op::level,i,c.minimum+p*(c.maximum-c.minimum));
        }
        return 0;
    }
    case WM_COMMAND: {
        if(HIWORD(wp)!=BN_CLICKED||app.busy) return 0;
        int id=LOWORD(wp);
        if(id>=mute_id&&id<mute_id+3&&app.connected) {
            unsigned index=id-mute_id;
            bool muted=SendMessageW(app.mutes[index],BM_GETCHECK,0,0)==BST_CHECKED;
            launch(Op::mute,index,0,muted);
        } else if(id==save_id&&app.connected) launch(Op::save);
        else if(id==load_id&&app.connected) {
            if(MessageBoxW(w,L"Apply saved levels and mute states to all three domains? Remove headphones before proceeding.",L"Apply profile",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)==IDYES) launch(Op::load);
        } else if(id==refresh_id) launch(Op::poll);
        return 0;
    }
    case done_msg: {
        std::unique_ptr<Result> result(reinterpret_cast<Result*>(lp));
        if(app.worker.joinable()) app.worker.join();
        app.busy=false;
        if(app.closing) { DestroyWindow(w); return 0; }
        if(result->error.empty()) {
            app.connected=true; app.identity=result->identity; app.current=result->state;
            SetWindowTextW(app.status,result->notice.empty()?L"DIGIMORE D-530 connected | Independent hardware controls":result->notice.c_str());
            show_state();
        } else {
            app.connected=false; app.identity.clear();
            SetWindowTextW(app.status,result->error.c_str());
            for(auto h:app.values) SetWindowTextW(h,L"Unavailable");
            SendMessageW(app.meter,PBM_SETPOS,0,0); SetWindowTextW(app.meter_text,L"Meter unavailable");
        }
        enabled(); return 0;
    }
    case WM_CLOSE:
        app.closing=true; KillTimer(w,1); enabled();
        if(!app.busy) DestroyWindow(w);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: return DefWindowProcW(w,msg,wp,lp);
    }
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) {
    INITCOMMONCONTROLSEX cc{sizeof(cc),ICC_BAR_CLASSES|ICC_PROGRESS_CLASS}; InitCommonControlsEx(&cc);
    WNDCLASSW cls{}; cls.lpfnWndProc=wnd; cls.hInstance=instance; cls.lpszClassName=L"MIC32Studio";
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW); cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);
    if(!RegisterClassW(&cls)) return 1;
    HWND w=CreateWindowExW(0,cls.lpszClassName,L"MIC-32 Studio | DIGIMORE D-530",WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,CW_USEDEFAULT,760,535,nullptr,nullptr,instance,nullptr);
    if(!w) return 1; ShowWindow(w,show); UpdateWindow(w);
    MSG m{}; while(GetMessageW(&m,nullptr,0,0)>0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if(app.worker.joinable()) app.worker.join(); return static_cast<int>(m.wParam);
}
