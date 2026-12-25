#include "preview.h"
#include "playback-navigation.h"
#include <iostream>
#include <stdexcept>

void require(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}

void playbackRedirects() {
    using Action=PlaybackNavigation::Action;
    for(const auto page:{L"https://www.primevideo.com/detail/abc_1-2",
                         L"https://www.primevideo.com/-/ja/detail/def",
                         L"https://www.amazon.co.jp/gp/video/detail/0EXAMPLE0123456789ABCDEF01"}) {
        PlaybackNavigation route(page);
        require(route.site==PlaybackSite::prime && route.entry==std::wstring(page)+L"?autoplay=1" &&
                route.original==page,"Prime autoplay changed the QR identity");
        require(route.starting(route.entry,1) && !route.atPlayer(),"Premature Prime startup");
        route.completed(1,true,page,100);
        require(route.atPlayer(),"Prime stripped autoplay");
        route.changed(L"https://www.amazon.co.jp/ap/signin",200);
        require(!route.atPlayer(),"Prime keyboard shortcut allowed outside player");
    }
    for(auto page:{L"https://www.nicovideo.jp/watch/sm123",L"https://www.nicovideo.jp/watch/so123"}) {
        PlaybackNavigation route(page);
        require(route.site==PlaybackSite::nico && route.entry==page,"Nico route changed");
    }
    for(auto page:{L"https://www.amazon.co.jp.example/gp/video/detail/abc",
                   L"https://www.primevideo.com/detail/abc/extra",L"https://www.amazon.co.jp/ap/signin",
                   L"https://www.primevideo.com/detail/abc?custom=1",L"https://www.nicovideo.jp/watch/sm",
                   L"https://www.nicovideo.jp/watch/sm123?custom=1",L"https://www.nicovideo.jp/watch/so2/",
                   L"https://www.nicovideo.jp/watch/sm1extra",L"https://www.nicovideo.jp.example/watch/so1",
                   L"https://www.netflix.com/watch/123"}) {
        PlaybackNavigation route(page);
        require(route.site==PlaybackSite::standard && route.entry==page,"Unexpected site-specific control");
    }
    struct Case {const wchar_t *player,*login,*home;};
    for(const auto& [page,login,home]:{
        Case{L"https://www.netflix.com/watch/123",L"https://www.netflix.com/login?next=/watch/456",
             L"https://www.netflix.com/browse"},
        Case{L"https://www.primevideo.com/-/ja/detail/abc",L"https://www.amazon.com/ap/signin",
             L"https://www.primevideo.com/-/ja/"},
        Case{L"https://www.amazon.co.jp/gp/video/detail/xyz",L"https://www.amazon.co.jp/ap/mfa",
             L"https://www.amazon.co.jp/gp/video/storefront/"},
        Case{L"https://abema.tv/video/episode/test",L"https://abema.tv/account",
             L"https://abema.tv/"},
        Case{L"https://www.nicovideo.jp/watch/sm123",L"https://account.nicovideo.jp/login",
             L"https://www.nicovideo.jp/my/"} }) {
        const auto* provider=loginServiceFor(page);
        require(provider,"Unknown playback provider");
        PlaybackNavigation route(page);
        require(route.starting(route.entry,1) && !route.signingIn(),"Player opened login");
        require(route.starting(login,1) && route.signingIn(),"Redirect did not suspend capture");
        route.completed(1,true,login,100);
        require(route.poll(1000)==Action::none,"Interrupted sign-in");
        require(route.starting(home,2),"Blocked sign-in landing");
        route.changed(home,1100);
        route.completed(1,true,home,1200);
        require(route.poll(2100)==Action::none,"Stale completion advanced navigation");
        route.completed(2,false,home,2200);
        require(route.poll(3000)==Action::none,"Failed navigation finished sign-in");
        require(route.starting(home,3),"Blocked landing retry");
        route.completed(3,true,home,3100);
        require(route.poll(3200)==Action::none && route.poll(3700)==Action::returnToPlayer &&
                route.original==page && route.poll(4700)==Action::none,"Did not return once to original QR");
        require(route.starting(login,4),"Blocked second challenge");
        route.completed(4,true,login,4800);
        route.changed(home,4900);
        require(route.poll(6000)==Action::none && route.signingIn(),"Automatic redirect loop");
        const auto natural=std::wstring(page)+L"?from=home";
        require(route.starting(natural,5),"Site return was blocked");
        route.completed(5,true,natural,6100);
        require(!route.atPlayer() && route.poll(6400)==Action::resume && route.atPlayer(),
                "Natural return reloaded player");
        route.changed(login,6500);
        require(route.signingIn(),"Same-document sign-in went undetected");
        route.changed(home,6600);
        route.changed(page,6700);
        require(route.poll(7400)==Action::resume && route.poll(8200)==Action::none,
                "Competed with site's own redirect");
    }
    const std::wstring page=L"https://www.netflix.com/watch/123";
    PlaybackNavigation route(page);
    for(auto uri:{L"http://www.netflix.com/login",L"https://www.netflix.com.example/login",
                  L"https://www.netflix.com@other.example/login",L"https://account.nicovideo.jp/login",
                  L"https://www.amazon.com/ap/signin",L"file:///login"})
        require(!route.starting(uri,1) && !route.signingIn(),"External login accepted");
    route.changed(L"https://www.netflix.com/login-article?next=/login",10);
    require(!route.signingIn(),"Matched a partial login route or query");
    route.changed(L"https://www.netflix.com/ProfilesGate",20);
    route.changed(L"https://www.netflix.com/help",30);
    require(route.signingIn() && route.poll(1100)==Action::none,"Interrupted profile or help page");
    const auto login=L"https://www.netflix.com/jp/login";
    const auto home=L"https://www.netflix.com/browse";
    PlaybackNavigation spa(page);
    require(spa.starting(login,1) && spa.signingIn(),"Localized login missed");
    spa.completed(1,true,login,100);
    spa.changed(page,200);
    require(spa.poll(500)==Action::returnToPlayer,"Login document was missing media observers");
    require(spa.starting(page,2),"Player reload blocked");
    spa.completed(2,true,page,600);
    require(spa.poll(900)==Action::resume && !spa.signingIn(),"Reload did not restart capture");
    require(spa.starting(login,3),"Subsequent login blocked");
    spa.completed(3,true,login,1100);
    spa.changed(home,1200);
    require(spa.poll(2000)==Action::none,"Delayed login loop reloaded the player");
    require(spa.starting(page,4),"Natural return blocked");
    spa.completed(4,true,page,2100);
    require(spa.poll(2400)==Action::resume,"Natural return navigated twice");
    spa.changed(login,8000);
    spa.changed(home,8100);
    require(spa.poll(8800)==Action::returnToPlayer,"Later sign-in was permanently blocked");
    auto custom=L"https://example.org/watch/1";
    PlaybackNavigation unknown(custom);
    require(unknown.starting(L"https://example.org/login",1) && !unknown.signingIn() &&
            !unknown.starting(L"https://www.netflix.com/login",2),"Custom playback origin changed");
    auto prime=L"https://www.primevideo.com/detail/abc";
    PlaybackNavigation amazon(prime);
    require(!amazon.starting(L"https://www.amazon.com/unrelated",1),"Broad Amazon redirect");
}

int wmain(int argc,wchar_t** argv) try {
    if(argc!=2) return 2;
    playbackRedirects();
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
