#include "settings-window.h"
#include "settings-ids.h"
#include <shlobj.h>
#include <winrt/base.h>
#include <charconv>
#include <fstream>
#include <string>

namespace fs=std::filesystem;
namespace {
struct Field {
    int id;
    const char* name;
    unsigned ViewerSettings::*member;
    unsigned minimum,maximum;
    bool check() const {return maximum==1;}
};
// The dialog and the file reader enforce the same limits. Confirmation must
// fit inside the 500 ms candidate lifetime, even with a second capture.
constexpr Field fields[]{
    {IDC_TRACK,"trackMs",&ViewerSettings::trackMs,1,500},
    {IDC_HIDE,"hideSeconds",&ViewerSettings::hideSeconds,1,3600},
    {IDC_CLOSE_PAGE,"closeSeconds",&ViewerSettings::closeSeconds,0,86400},
    {IDC_FPS,"maxFps",&ViewerSettings::maxFps,0,240},
    {IDC_CLOCK,"clockMs",&ViewerSettings::clockMs,50,5000},
    {IDC_SEEK_CLOCK,"seekClockMs",&ViewerSettings::seekClockMs,25,1000},
    {IDC_MOVING,"movingMs",&ViewerSettings::movingMs,0,500},
    {IDC_BOOST,"boostMs",&ViewerSettings::boostMs,0,5000},
    {IDC_UNSTABLE,"unstableMs",&ViewerSettings::unstableMs,1,500},
    {IDC_SEARCH,"searchMs",&ViewerSettings::searchMs,10,1000},
    {IDC_SEARCH_SECONDS,"searchSeconds",&ViewerSettings::searchSeconds,0,3600},
    {IDC_IDLE,"idleMs",&ViewerSettings::idleMs,100,60000},
    {IDC_CONFIRM,"confirmMs",&ViewerSettings::confirmMs,1,300},
    {IDC_ACQUIRE,"acquireMs",&ViewerSettings::acquireMs,10,500},
    {IDC_WIDTH_CM,"widthCm",&ViewerSettings::widthCm,0,29999},
    {IDC_PREDICT,"predictMotion",&ViewerSettings::predictMotion,0,1},
    {IDC_FIXED,"fixedAnchor",&ViewerSettings::fixedAnchor,0,1},
    {IDC_EXIT_SCENE,"exitWithScene",&ViewerSettings::exitWithScene,0,1}
};
static_assert(std::size(loginServices)==IDC_LOGIN_LAST-IDC_LOGIN_FIRST+1);

bool parseValue(ViewerSettings& settings,const Field& field,std::string_view text) {
    unsigned n=0;
    auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(error!=std::errc{} || end!=text.data()+text.size() || n<field.minimum || n>field.maximum)
        return false;
    settings.*field.member=n;
    return true;
}

// The command line can shorten, but never extend, the time to hide.
unsigned hideLimit(const ViewerSettings& s,unsigned timeout) {
    return timeout ? std::min(timeout,s.hideSeconds) : s.hideSeconds;
}

int timingConflict(const ViewerSettings& s,unsigned timeout) {
    if(s.closeSeconds && s.closeSeconds<s.hideSeconds) return IDC_CLOSE_PAGE;
    const auto seconds=hideLimit(s,timeout);
    if(s.maxFps==1 && seconds==1) return IDC_FPS;
    if(s.clockMs>=seconds*1000) return IDC_CLOCK;
    return 0;
}

bool readSettings(const fs::path& path,ViewerSettings& result,unsigned timeout) {
    if(path.empty() || !fs::exists(path)) return true;
    if(fs::file_size(path)>8192) return false;
    std::ifstream input(path);
    std::string line;
    bool found=false;
    while(std::getline(input,line)) {
        if(line.empty()) continue;
        const auto eq=line.find('=');
        if(eq==std::string::npos) return false;
        for(const auto& field:fields) if(line.compare(0,eq,field.name)==0) {
            if(!parseValue(result,field,std::string_view(line).substr(eq+1))) return false;
            found=true;
            break;
        }
    }
    return input.eof() && !input.bad() && found && !timingConflict(result,timeout);
}

bool writeSettings(const fs::path& path,const ViewerSettings& settings) {
    if(path.empty()) return false;
    const auto dir=path.parent_path();
    fs::create_directories(dir);
    // Replace only after a complete write. The viewer may be reading this
    // file while the independent settings process is saving it.
    wchar_t temp[MAX_PATH]{};
    if(!GetTempFileNameW(dir.c_str(),L"osy",0,temp)) return false;
    std::ofstream out{fs::path(temp)};
    for(const auto& field:fields) out<<field.name<<'='<<settings.*field.member<<'\n';
    out.close();
    if(out && MoveFileExW(temp,path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp);
    return false;
}
}

fs::path SettingsWindow::localPath() {
    wchar_t local[MAX_PATH]{};
    if(FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,0,local))) return {};
    return fs::path(local)/L"OverlaySync"/L"settings.ini";
}

SettingsWindow::SettingsWindow(const anchor::UrlPolicy& urls,fs::path file,unsigned timeout)
    : policy(urls),path(std::move(file)),playerTimeout(timeout) {
    reload();
}

SettingsWindow::~SettingsWindow() {
    if(window) DestroyWindow(window);
}

void SettingsWindow::reload() {
    ViewerSettings loaded;
    try {invalid=!readSettings(path,loaded,playerTimeout);}
    catch(const fs::filesystem_error&) {invalid=true;}
    if(invalid || loaded==values) return;
    values=loaded;
    if(window && !editing) fill(values);
}

void SettingsWindow::status(const wchar_t* message,bool failed) {
    error=failed;
    SetDlgItemTextW(window,IDC_STATUS,message);
}

void SettingsWindow::fill(const ViewerSettings& settings) {
    filling=true;
    for(const auto& field:fields) {
        const auto n=settings.*field.member;
        if(field.check()) CheckDlgButton(window,field.id,n?BST_CHECKED:BST_UNCHECKED);
        else SetDlgItemInt(window,field.id,n,FALSE);
    }
    EnableWindow(GetDlgItem(window,IDC_PREDICT),!settings.fixedAnchor);
    filling=editing=false;
    invalidField=0;
    EnableWindow(GetDlgItem(window,IDOK),TRUE);
    if(invalid) status(L"設定を読み込めません。保存し直してください。",true);
    else status(L"");
}

bool SettingsWindow::validate(ViewerSettings& next) {
    auto reject=[&](int id,const std::wstring& message) {
        invalidField=id;
        EnableWindow(GetDlgItem(window,IDOK),FALSE);
        status(message.c_str(),true);
        return false;
    };
    for(const auto& field:fields) {
        if(field.check()) next.*field.member=IsDlgButtonChecked(window,field.id)==BST_CHECKED;
        else {
            char text[32]{};
            GetDlgItemTextA(window,field.id,text,sizeof text);
            if(!parseValue(next,field,text))
                return reject(field.id,std::to_wstring(field.minimum)+L" ～ "+
                               std::to_wstring(field.maximum)+L" の整数を入力してください。");
        }
    }
    switch(timingConflict(next,playerTimeout)) {
    case IDC_CLOSE_PAGE:
        return reject(IDC_CLOSE_PAGE,L"ページを閉じるまでの時間は "+
            std::to_wstring(next.hideSeconds)+L" 秒以上か 0 にしてください。");
    case IDC_FPS:
        return reject(IDC_FPS,L"詳細設定の最大追跡 fps は 0 か 2 以上にしてください。");
    case IDC_CLOCK:
        return reject(IDC_CLOCK,L"詳細設定の中央 QR は "+
            std::to_wstring(1000*hideLimit(next,playerTimeout)-1)+L" ms 以下にしてください。");
    }
    invalidField=0;
    EnableWindow(GetDlgItem(window,IDOK),TRUE);
    status(L"");
    return true;
}

void SettingsWindow::save() {
    ViewerSettings next;
    if(!validate(next)) return;
    bool saved=false;
    try {saved=writeSettings(path,next);}
    catch(const fs::filesystem_error&) {}
    if(!saved) return status(L"設定ファイルを保存できませんでした。",true);
    values=next;
    invalid=editing=false;
    status(L"設定を保存しました。");
    // Send no paths or settings via window messages. A running viewer
    // reads and validates its own per-user file.
    if(!GetWindow(window,GW_OWNER)) {
        HWND viewer=nullptr;
        while((viewer=FindWindowExW(nullptr,viewer,L"OverlaySyncPreview",nullptr)))
            PostMessageW(viewer,viewerSettingsSaved,0,0);
    }
}

void SettingsWindow::expand(bool show) {
    if(expanded==show) return;
    expanded=show;
    SetDlgItemTextW(window,IDC_DETAILS,show?L"▲  詳細設定":L"▼  詳細設定");
    RECT section{0,143,0,297},bounds{};
    MapDialogRect(window,&section);
    const auto delta=(show?1:-1)*(section.bottom-section.top);
    GetWindowRect(window,&bounds);
    for(HWND child=GetWindow(window,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT)) {
        RECT r{};
        GetWindowRect(child,&r);
        MapWindowPoints(nullptr,window,reinterpret_cast<POINT*>(&r),2);
        const int id=GetDlgCtrlID(child);
        if(id==IDC_DIVIDER || id==IDC_STATUS || id==IDC_DEFAULTS || id==IDOK || id==IDCANCEL)
            SetWindowPos(child,nullptr,r.left,r.top+delta,0,0,SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER);
        else if(r.top>=section.top) ShowWindow(child,show?SW_SHOWNA:SW_HIDE);
    }
    const auto height=bounds.bottom-bounds.top+delta;
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor))
        bounds.top=std::max(monitor.rcWork.top,std::min(bounds.top,monitor.rcWork.bottom-height));
    SetWindowPos(window,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,height,
                 SWP_NOZORDER|SWP_NOACTIVATE);
    InvalidateRect(window,nullptr,TRUE);
}

void SettingsWindow::allowLogin(bool allowed) {
    if(allowed==loginAllowed) return;
    loginAllowed=allowed;
    if(!allowed) requested=nullptr;
    if(window) updateLoginButtons();
}

void SettingsWindow::updateLoginButtons() {
    SetDlgItemTextW(window,IDC_LOGIN_LABEL,loginAllowed ? L"配信サービスにログイン" :
                    L"再生中です。ログイン操作はプレビューの F2 から行えます。");
    for(int id=IDC_LOGIN_FIRST;id<=IDC_LOGIN_LAST;++id)
        EnableWindow(GetDlgItem(window,id),loginAllowed && loginServices[id-IDC_LOGIN_FIRST].enabled(policy));
}

INT_PTR CALLBACK SettingsWindow::dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto self=reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        self=reinterpret_cast<SettingsWindow*>(lp);
        SetWindowLongPtrW(wnd,DWLP_USER,lp);
        self->window=wnd;
        auto icon=LoadIconW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(101));
        SendMessageW(wnd,WM_SETICON,ICON_BIG,reinterpret_cast<LPARAM>(icon));
        LOGFONTW font{};
        auto normal=reinterpret_cast<HFONT>(SendMessageW(wnd,WM_GETFONT,0,0));
        if(GetObjectW(normal,sizeof font,&font)) {
            font.lfWeight=FW_BOLD;
            self->heading=CreateFontIndirectW(&font);
            if(self->heading) for(int id:{IDC_LOGIN_LABEL,IDC_TIMEOUT_LABEL})
                SendDlgItemMessageW(wnd,id,WM_SETFONT,reinterpret_cast<WPARAM>(self->heading),FALSE);
        }
        for(const auto& field:fields) if(!field.check())
            SendDlgItemMessageW(wnd,field.id,EM_SETLIMITTEXT,9,0);
        for(int id=IDC_LOGIN_FIRST;id<=IDC_LOGIN_LAST;++id)
            SetDlgItemTextW(wnd,id,loginServices[id-IDC_LOGIN_FIRST].label);
        self->updateLoginButtons();
        self->fill(self->values);
        self->expanded=true;
        self->expand(false);
        return TRUE;
    }
    if(!self) return FALSE;
    if(msg==WM_CTLCOLORSTATIC) {
        const auto id=GetDlgCtrlID(reinterpret_cast<HWND>(lp));
        if(id==IDC_STATUS || id==IDC_LOGIN_LABEL || id==IDC_TIMEOUT_LABEL) {
            auto dc=reinterpret_cast<HDC>(wp);
            SetTextColor(dc,id==IDC_STATUS && self->error ? RGB(169,37,24) : RGB(0,89,88));
            SetBkMode(dc,TRANSPARENT);
            return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_3DFACE));
        }
    }
    if(msg==WM_COMMAND) {
        const int id=LOWORD(wp);
        if(HIWORD(wp)==BN_CLICKED) {
            if(id>=IDC_LOGIN_FIRST && id<=IDC_LOGIN_LAST) {
                const auto& service=loginServices[id-IDC_LOGIN_FIRST];
                if(self->loginAllowed && service.enabled(self->policy)) self->requested=&service;
            } else if(id==IDC_DETAILS) {
                if(self->invalidField>=IDC_FPS) {
                    self->expand(true);
                    auto edit=GetDlgItem(wnd,self->invalidField);
                    SetFocus(edit);
                    SendMessageW(edit,EM_SETSEL,0,-1);
                } else self->expand(!self->expanded);
            }
            else if(id==IDC_DEFAULTS) {
                self->fill({});
                self->editing=true;
                self->status(L"初期値に戻しました。保存すると反映されます。");
            } else if(id==IDOK) self->save();
            else if(id==IDCANCEL) DestroyWindow(wnd);
            else if(id>=IDC_PREDICT && id<=IDC_EXIT_SCENE) {
                EnableWindow(GetDlgItem(wnd,IDC_PREDICT),!IsDlgButtonChecked(wnd,IDC_FIXED));
                self->editing=true;
                ViewerSettings next;
                self->validate(next);
            }
            return TRUE;
        }
        if(HIWORD(wp)==EN_CHANGE && !self->filling) {
            self->editing=true;
            ViewerSettings next;
            self->validate(next);
        }
    }
    if(msg==WM_CLOSE) {DestroyWindow(wnd);return TRUE;}
    if(msg==WM_NCDESTROY) {
        if(self->heading) DeleteObject(self->heading);
        self->heading=nullptr;
        self->window=nullptr;
        self->requested=nullptr;
        SetWindowLongPtrW(wnd,DWLP_USER,0);
    }
    return FALSE;
}

void SettingsWindow::open(HWND owner,bool show) {
    if(!window && !CreateDialogParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDD_SETTINGS),
                                      owner,dialog,reinterpret_cast<LPARAM>(this)))
        winrt::throw_last_error();
    if(show) {
        ShowWindow(window,SW_RESTORE);
        SetForegroundWindow(window);
    }
}
