#pragma once
#include "login-services.h"
#include <windows.h>
#include <winrt/base.h>
#include <vector>

struct Preview {
    HWND wnd{};
    std::wstring waiting;
    bool offerLogin=true;
    struct Button { HWND hwnd; const LoginService* service; };
    std::vector<Button> buttons;
    const LoginService* requested=nullptr;
    bool visible() const {return IsWindowVisible(wnd) && !IsIconic(wnd);}

    static void text(HDC dc,RECT rect,const wchar_t* label,int size,COLORREF color,int weight=FW_NORMAL) {
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,color);
        auto font=CreateFontW(-size,0,0,0,weight,0,0,0,DEFAULT_CHARSET,0,0,
            CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Yu Gothic UI");
        auto old=SelectObject(dc,font);
        DrawTextW(dc,label,-1,&rect,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_NOPREFIX);
        SelectObject(dc,old);
        DeleteObject(font);
    }

    void layout() {
        RECT r{};
        GetClientRect(wnd,&r);
        int x=(r.right-int(buttons.size())*168+12)/2;
        for(auto& b:buttons) {
            MoveWindow(b.hwnd,x,r.bottom/2+28,156,50,TRUE);
            x+=168;
        }
    }

    static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        auto self=reinterpret_cast<Preview*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if(!self) return DefWindowProcW(w,msg,wp,lp);
        if(msg==WM_SIZE && wp!=SIZE_MINIMIZED) self->layout();
        if(msg==WM_COMMAND && HIWORD(wp)==BN_CLICKED && self->offerLogin && !self->waiting.empty()) {
            for(auto& b:self->buttons) if(b.hwnd==reinterpret_cast<HWND>(lp)) self->requested=b.service;
            return 0;
        }
        if(msg==WM_DRAWITEM) {
            auto& item=*reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            for(auto& b:self->buttons) if(item.hwndItem==b.hwnd) {
                auto dc=item.hDC;
                SetDCBrushColor(dc,item.itemState&ODS_SELECTED ? RGB(30,88,88) : RGB(27,45,59));
                FillRect(dc,&item.rcItem,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                if(item.itemState&ODS_FOCUS) {
                    SetDCBrushColor(dc,RGB(99,238,215));
                    FrameRect(dc,&item.rcItem,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                }
                text(dc,item.rcItem,b.service->label,18,RGB(239,247,249),FW_SEMIBOLD);
                return TRUE;
            }
        }
        if((msg==WM_PAINT || msg==WM_PRINTCLIENT) && !self->waiting.empty()) {
            PAINTSTRUCT paint{};
            auto dc=msg==WM_PAINT ? BeginPaint(w,&paint) : reinterpret_cast<HDC>(wp);
            RECT r{}; GetClientRect(w,&r);
            SetDCBrushColor(dc,RGB(9,17,25));
            FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            const int y=r.bottom/2;
            auto row=[&](int dy){return RECT{0,y+dy-21,r.right,y+dy+21};};
            const bool login=self->offerLogin && !self->buttons.empty();
            text(dc,row(login?-103:0),self->waiting.c_str(),24,RGB(99,238,215),FW_SEMIBOLD);
            if(login) {
                text(dc,row(-12),L"配信サービスにログイン",20,RGB(239,247,249),FW_SEMIBOLD);
                text(dc,row(116),L"ログインが済んだら、開いたウィンドウを閉じてください。",16,RGB(173,193,206));
            }
            if(msg==WM_PAINT) EndPaint(w,&paint);
            return 0;
        }
        return DefWindowProcW(w,msg,wp,lp);
    }

    void create(const wchar_t* caption,const anchor::UrlPolicy* policy) {
        WNDCLASSW wc{};
        wc.lpfnWndProc=proc;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"VRCOverlayPreview";
        wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) winrt::throw_last_error();
        wnd=CreateWindowExW(0,wc.lpszClassName,caption,WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,
            CW_USEDEFAULT,CW_USEDEFAULT,960,580,nullptr,nullptr,wc.hInstance,nullptr);
        if(!wnd) winrt::throw_last_error();
        SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
        if(policy) for(auto& service:loginServices) if(service.enabled(*policy)) {
            auto button=CreateWindowExW(0,L"BUTTON",service.label,WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,
                0,0,0,0,wnd,reinterpret_cast<HMENU>(100+buttons.size()),wc.hInstance,nullptr);
            if(!button) winrt::throw_last_error();
            buttons.push_back({button,&service});
        }
        layout();
    }

    bool key(const MSG& msg) {
        if(!offerLogin || waiting.empty() || buttons.empty() || msg.message!=WM_KEYDOWN ||
           (msg.hwnd!=wnd && !IsChild(wnd,msg.hwnd))) return false;
        if(msg.wParam==VK_TAB) {
            SetFocus(GetNextDlgTabItem(wnd,msg.hwnd==wnd?nullptr:msg.hwnd,GetKeyState(VK_SHIFT)<0));
            return true;
        }
        if(msg.wParam==VK_RETURN && msg.hwnd!=wnd) {
            if(!(msg.lParam&(1<<30))) SendMessageW(msg.hwnd,BM_CLICK,0,0);
            return true;
        }
        return false;
    }

    void waitText(const std::wstring& s,bool login=true) {
        if(waiting==s && offerLogin==login) return;
        waiting=s;
        offerLogin=login;
        const bool show=login && !s.empty();
        if(!show) requested=nullptr;
        if(!show && IsChild(wnd,GetFocus())) SetFocus(wnd);
        for(auto& b:buttons) ShowWindow(b.hwnd,show?SW_SHOWNA:SW_HIDE);
        InvalidateRect(wnd,nullptr,FALSE);
    }
    ~Preview(){if(IsWindow(wnd)) DestroyWindow(wnd);}
};
