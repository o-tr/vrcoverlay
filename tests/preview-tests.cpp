#include "preview.h"
#include "playback-navigation.h"
#include <iostream>
#include <stdexcept>

void require(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}

void playbackNotices() {
    using enum PlaybackNotice;
    static_assert(Preview::noticeWidth*9==Preview::noticeHeight*16);
    require(Preview::noticePixels(none).empty(),"Unexpected overlay before QR lock");
    std::vector<std::vector<uint32_t>> cards;
    for(auto value:{loading,signIn,survey,closeLogin}) {
        auto pixels=Preview::noticePixels(value);
        require(pixels.size()==Preview::noticeWidth*Preview::noticeHeight,"Missing status card");
        require(std::all_of(pixels.begin(),pixels.end(),[](uint32_t p){return (p>>24)==255;}),
                "Transparent status card");
        require(std::count_if(pixels.begin(),pixels.end(),[](uint32_t p){return (p&255)>160;})>1000,
                "Missing text on status card");
        require(std::find(cards.begin(),cards.end(),pixels)==cards.end(),"Indistinguishable status cards");
        cards.push_back(std::move(pixels));
    }
}

void netflixPostplay() {
    const std::wstring title=L"https://www.netflix.com/watch/123";
    PlaybackNavigation route(title);
    require(route.starting(title,1),"Netflix title rejected");
    route.completed(1,true,title,100);
    const auto revision=route.playerRevision();
    route.reportPlayback(revision,8999,L"called");
    require(!route.rewindPostplay(20),"Reopened during a normal seek");
    // The prompt can first be observed in the response to a rewind.
    route.reportPlayback(revision,20,L"postplay");
    require(!route.rewindPostplay(8998) && !route.rewindPostplay(-1),"Jitter or a missing QR caused a reload");
    require(route.rewindPostplay(20) && route.entry==title,
            "Did not reopen the original title");
    route.reportPlayback(revision,8999,L"postplay");
    require(!route.rewindPostplay(10),"Postplay reload loop");
    require(route.starting(title,2),"Could not return to title");
    route.completed(2,true,title,200);
    const auto current=route.playerRevision();
    route.reportPlayback(current,21,L"ad");
    require(!route.rewindPostplay(1),"Ad took over playback");
    route.reportPlayback(current,22,L"aligned");
    route.reportPlayback(revision,8999,L"postplay");
    require(!route.rewindPostplay(2),"Stale postplay callback accepted");
    route.reportPlayback(current,8999,L"postplay");
    route.clearPostplay();
    route.reportPlayback(current,8999,L"postplay");
    require(!route.rewindPostplay(10),"Reopened after a manual operation");
    route.reportPlayback(route.playerRevision(),8999,L"postplay");
    route.changed(L"https://www.netflix.com/watch/456?next=1",300);
    require(route.rewindPostplay(500) && route.entry==title,"Autoplay lost the QR title");
    route.changed(title,400);
    route.reportPlayback(route.playerRevision(),500,L"aligned");
    route.reportPlayback(route.playerRevision(),8999,L"postplay");
    route.changed(L"https://www.netflix.com/login",500);
    require(route.signingIn() && !route.rewindPostplay(10),"Interrupted login");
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
        const auto revision=route.playerRevision();
        route.changed(route.entry,150);
        require(revision && route.playerRevision() && route.playerRevision()!=revision,
                "Stale Prime startup result accepted across a URL change");
        const auto challenge=L"https://www.amazon.co.jp/ap/signin?ref=watch";
        require(route.starting(challenge,2) && route.signingIn() && !route.playerRevision(),
                "Prime sign-in in Japan was blocked or kept shortcut control");
        route.completed(2,true,challenge,200);
        require(route.poll(900)==Action::none,"Navigated during an Amazon challenge");
    }
    for(auto page:{L"https://www.nicovideo.jp/watch/sm123",L"https://www.nicovideo.jp/watch/so123"}) {
        PlaybackNavigation route(page);
        require(route.site==PlaybackSite::nico && route.entry==page,"Nico route changed");
    }
    const auto episode=L"https://abema.tv/video/episode/12-34_s1_p5";
    PlaybackNavigation abema(episode);
    require(abema.site==PlaybackSite::abema && abema.entry==episode,"ABEMA episode route changed");
    PlaybackNavigation netflix(L"https://www.netflix.com/watch/123");
    require(netflix.site==PlaybackSite::netflix && netflix.entry==netflix.original,"Netflix watch route changed");
    for(auto page:{L"https://www.amazon.co.jp.example/gp/video/detail/abc",
                   L"https://www.primevideo.com/detail/abc/extra",L"https://www.amazon.co.jp/ap/signin",
                   L"https://www.primevideo.com/detail/abc?custom=1",L"https://www.nicovideo.jp/watch/sm",
                   L"https://www.nicovideo.jp/watch/sm123?custom=1",L"https://www.nicovideo.jp/watch/so2/",
                   L"https://www.nicovideo.jp/watch/sm1extra",L"https://www.nicovideo.jp.example/watch/so1",
                   L"https://abema.tv/video/episode/",L"https://abema.tv/video/episode/x?custom=1",
                   L"https://abema.tv/video/title/12-34",L"https://abema.tv/now-on-air/example",
                   L"https://abema.tv.example/video/episode/x",L"https://www.netflix.com/watch/123a",
                   L"https://www.netflix.com/watch/",L"https://www.netflix.com/title/123",
                   L"https://www.netflix.com/watch/123?other=1",L"https://www.netflix.com.example/watch/123"}) {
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
        require(!route.hasDocument(),"Empty browser ready for capture");
        require(route.starting(login,1) && route.signingIn(),"Redirect did not suspend capture");
        route.completed(1,true,login,100);
        require(route.hasDocument() && !route.returningToPlayer(),"Missing sign-in notice");
        require(route.poll(1000)==Action::none,"Interrupted sign-in");
        require(route.starting(home,2),"Blocked sign-in landing");
        route.changed(home,1100);
        route.completed(1,true,home,1200);
        require(route.poll(2100)==Action::none,"Stale completion advanced navigation");
        route.completed(2,false,home,2200);
        require(route.poll(3000)==Action::none,"Failed navigation finished sign-in");
        require(route.starting(home,3),"Blocked landing retry");
        route.completed(3,true,home,3100);
        if(auto check=route.beginHomeCheck(3100)) route.homeReady(check,3100);
        require(route.poll(3200)==Action::none && route.poll(3700)==Action::returnToPlayer &&
                route.original==page && route.poll(4700)==Action::none,"Did not return once to original QR");
        require(route.starting(login,4),"Blocked second challenge");
        route.completed(4,true,login,4800);
        route.changed(home,4900);
        require(route.poll(6000)==Action::none && route.signingIn(),"Automatic redirect loop");
        const auto natural=std::wstring(page)+L"?from=home";
        require(route.starting(natural,5),"Site return was blocked");
        require(route.returningToPlayer() && !route.hasDocument(),"Sign-in notice during redirect");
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
    PlaybackNavigation trailer(page);
    const auto publicTitle=L"https://www.netflix.com/jp/title/123";
    require(trailer.starting(page,1) && trailer.starting(L"https://www.netflix.com/title/123",1) &&
            trailer.signingIn() && trailer.starting(publicTitle,1),"Netflix trailer redirect went to the overlay");
    trailer.completed(1,true,publicTitle,100);
    require(!trailer.atPlayer() && trailer.signingIn() && trailer.poll(6000)==Action::none,
            "Returned to a trailer without a login");
    require(trailer.starting(L"https://www.netflix.com/jp/login",2) && trailer.starting(publicTitle,2),
            "Netflix login or localized title rejected");
    trailer.completed(2,true,publicTitle,6200);
    require(trailer.poll(7000)==Action::returnToPlayer && trailer.starting(page,3) && trailer.starting(publicTitle,3),
            "Netflix login did not return to the requested watch URL");
    trailer.completed(3,true,publicTitle,7200);
    require(trailer.poll(14000)==Action::none && trailer.signingIn(),"Netflix trailer reload loop");
    require(trailer.starting(page,4),"Blocked Netflix player after trailer");
    trailer.completed(4,true,page,14100);
    require(trailer.poll(14500)==Action::resume && trailer.atPlayer(),"Netflix player never resumed");
    trailer.changed(publicTitle,15000);
    require(trailer.poll(16000)==Action::none && trailer.signingIn(),"Reused an earlier login on a new trailer");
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
    PlaybackNavigation direct(page);
    require(direct.starting(page,1) && direct.starting(home,1),"Blocked direct Netflix home redirect");
    direct.completed(1,true,home,100);
    require(direct.signingIn() && direct.poll(3000)==Action::none,"Direct profile picker was bypassed");
    direct.homeReady(direct.beginHomeCheck(3100),3200);
    require(direct.poll(4000)==Action::returnToPlayer && direct.starting(page,2),"No direct profile return");
    direct.completed(2,true,page,4100);
    require(direct.poll(4500)==Action::resume,"Reopened Netflix player stayed hidden");
    direct.changed(home,4600);
    require(!direct.signingIn() && !direct.beginHomeCheck(5200),"Took over manual catalogue navigation");
    require(direct.starting(home,3),"Blocked manual Netflix home navigation");
    direct.completed(3,true,home,5300);
    require(!direct.signingIn(),"Reloading a manual catalogue page forced a return");
    PlaybackNavigation chooser(page);
    require(chooser.starting(L"https://www.netflix.com/ProfilesGate",1) && chooser.starting(home,1),
            "Blocked Netflix profile picker");
    chooser.completed(1,true,home,100);
    const auto firstCheck=chooser.beginHomeCheck(200);
    require(firstCheck && !chooser.beginHomeCheck(450) && chooser.poll(5000)==Action::none,
            "Reloaded during Netflix profile selection");
    chooser.changed(L"https://www.netflix.com/jp/browse",5100);
    chooser.homeReady(firstCheck,5200);
    require(chooser.poll(6000)==Action::none,"Stale catalogue callback changed navigation");
    const auto current=chooser.beginHomeCheck(6100);
    chooser.homeReady(current,6200);
    require(current && chooser.poll(6500)==Action::none && chooser.poll(6800)==Action::returnToPlayer &&
            !chooser.beginHomeCheck(12000),"Did not reopen exactly once after profile selection");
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
    spa.homeReady(spa.beginHomeCheck(8100),8100);
    require(spa.poll(8800)==Action::returnToPlayer,"Later sign-in was permanently blocked");
    auto custom=L"https://example.org/watch/1";
    PlaybackNavigation unknown(custom);
    require(unknown.starting(L"https://example.org/login",1) && !unknown.signingIn() &&
            !unknown.starting(L"https://www.netflix.com/login",2),"Custom playback origin changed");
    auto prime=L"https://www.primevideo.com/detail/abc";
    PlaybackNavigation amazon(prime);
    for(auto url:{L"https://www.amazon.com/unrelated",L"https://www.amazon.co.jp/cart",
                  L"https://www.amazon.co.jp/gp/video/detail/abc",L"https://www.amazon.co.jp/appliances",
                  L"https://www.amazon.co.jp/gp/sign-in-example",L"https://www.amazon.co.jp.example/ap/signin",
                  L"https://www.amazon.co.jp@other.example/ap/signin",L"http://www.amazon.co.jp/ap/signin"})
        require(!amazon.starting(url,1) && !loginServiceFor(prime)->permits(url),"Broad Amazon redirect");
}

int wmain(int argc,wchar_t** argv) try {
    if(argc!=2) return 2;
    playbackNotices();
    playbackRedirects();
    netflixPostplay();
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
