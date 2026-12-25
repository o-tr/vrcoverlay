#include "preview.h"
#include <iostream>
#include <stdexcept>

void require(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}

int wmain(int argc,wchar_t** argv) try {
    if(argc!=2) return 2;
    const auto policy=anchor::UrlPolicy::load(argv[1]);
    Preview preview;
    preview.create(L"Preview test",&policy);
    preview.waitText(L"Waiting");
    require(preview.buttons.size()==std::size(loginServices),"Default services missing or duplicated");
    RECT client{};
    GetClientRect(preview.wnd,&client);
    LONG last=0;
    for(const auto& b:preview.buttons) {
        RECT r{};
        GetWindowRect(b.hwnd,&r);
        MapWindowPoints(nullptr,preview.wnd,reinterpret_cast<POINT*>(&r),2);
        require(r.left>=last && r.right<=client.right && r.top>=0 && r.bottom<=client.bottom,"Button layout");
        last=r.right;
        require(GetWindowLongW(b.hwnd,GWL_STYLE)&WS_VISIBLE,"Hidden button");
        SendMessageW(b.hwnd,BM_CLICK,0,0);
        require(preview.requested==b.service,"Button selected the wrong service");
        require(b.service->permits(b.service->page),"Entry blocked");
        for(auto url:{L"http://www.netflix.com/login",L"https://www.netflix.com.evil.example/",
                      L"https://www.amazon.co.jp@other.example/",L"https://other.example/",L"file:///test"})
            require(!b.service->permits(url),"Unexpected login destination");
    }
    preview.waitText(L"");
    require(!preview.requested,"Stale request after playback");
    for(const auto& b:preview.buttons) {
        require(!(GetWindowLongW(b.hwnd,GWL_STYLE)&WS_VISIBLE),"Button during playback");
        SendMessageW(b.hwnd,BM_CLICK,0,0);
        require(!preview.requested,"Login during playback");
    }
    preview.waitText(L"Recovering",false);
    for(const auto& b:preview.buttons) {
        require(!(GetWindowLongW(b.hwnd,GWL_STYLE)&WS_VISIBLE),"Button while muted");
        SendMessageW(b.hwnd,BM_CLICK,0,0);
        require(!preview.requested,"Unexpected login during recovery");
    }
    preview.waitText(L"Waiting");
    for(const auto& b:preview.buttons)
        require(GetWindowLongW(b.hwnd,GWL_STYLE)&WS_VISIBLE,"Missing login after expiry");
    const auto limited=anchor::UrlPolicy::parse(
        "https://www.nicovideo.jp/watch/sm{digits}\nhttps://www.nicovideo.jp/watch/so{digits}\n"
        "https://www.netflix.com.example/watch/{digits}\nhttps://example.org/watch/{slug}");
    Preview filtered;
    filtered.create(L"Filtered",&limited);
    require(filtered.buttons.size()==1,"Service filter");
    const auto& nico=*filtered.buttons.front().service;
    require(nico.permits(L"https://account.nicovideo.jp/login") &&
            nico.permits(L"https://www.nicovideo.jp/") &&
            !nico.permits(L"https://www.netflix.com/login"),"Login redirect isolation");
    Preview disabled;
    disabled.create(L"No preview",nullptr);
    require(disabled.buttons.empty(),"Buttons in diagnostic mode");
    std::cout<<"Preview buttons and login destinations verified\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n'; return 1;}
