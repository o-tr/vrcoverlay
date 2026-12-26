#pragma once
#include "login-services.h"
#include <cstdint>
#include <string>

// Top-level navigation only. Build the entry URL from the policy-checked QR.
// Never copy a return URL out of an authentication query.
class PlaybackNavigation {
    enum class Page { blocked, other, preview, login, netflixHome, nextTitle, landing, target };
    const LoginService* service;
    std::wstring root;
    uint64_t navigationId{},due{},retryAfter{},revision{},nextHomeCheck{};
    bool loading=false,login=false,visitedLogin=false,returned=false,playerDocument=false,refreshed=false;
    bool openedPlayer=false,documentReady=false;
    // Survive the short gap in clock observations during a QR seek.
    // A new watch document has its own script and Media Session handlers.
    struct Postplay {
        double last=-1;
        bool showing=false,reopening=false;
    } end;
    Page destination=Page::other;
    Page pending=Page::other;

    Page classify(std::wstring_view url) const {
        if(!url.starts_with(root)) return service && service->permits(url) ? Page::login : Page::blocked;
        const auto withoutHash=url.substr(0,url.find(L'#'));
        const auto resource=withoutHash.substr(0,withoutHash.find(L'?'));
        if((original.find(L'?')==original.npos ? resource : withoutHash)==original)
            return Page::target;
        if(!service) return Page::other;
        auto path=resource.substr(resource.find(L'/',8));
        // Prime Video also uses /-/ja/ and /-/en/ paths.
        if(path.starts_with(L"/-/") && path.find(L'/',3)!=path.npos)
            path.remove_prefix(path.find(L'/',3));
        const bool netflix=root==L"https://www.netflix.com/";
        if(netflix && path.size()>3 && path[3]==L'/' &&
           path[1]>=L'a' && path[1]<=L'z' && path[2]>=L'a' && path[2]<=L'z')
            path.remove_prefix(3);
        const auto under=[path](std::wstring_view prefix) {
            return path.starts_with(prefix) && (path.size()==prefix.size() || path[prefix.size()]=='/');
        };
        // A signed-out watch request can land on a localized trailer page
        // before any login page. Keep that trailer out of the VR overlay.
        if(netflix && under(L"/title") && original.starts_with(L"https://www.netflix.com/watch/"))
            return Page::preview;
        if(netflix && under(L"/browse")) return Page::netflixHome;
        if(site==PlaybackSite::netflix && service->controlsFor(resource)==PlaybackSite::netflix)
            return Page::nextTitle;
        if(under(L"/login") || under(L"/signin") || under(L"/sign-in") || under(L"/auth") ||
           (netflix && under(L"/signup")) ||
           under(L"/account") || under(L"/ap") || under(L"/gp/sign-in") ||
           under(L"/profiles") || under(L"/ProfilesGate") || under(L"/SwitchProfile"))
            return Page::login;
        // Keep password resets, verification, help and intermediate callbacks
        // interactive. Only a known home or playback route warrants a return.
        if(path==L"/" || under(L"/browse") || under(L"/watch") || under(L"/title") ||
           under(L"/detail") || under(L"/storefront") || under(L"/gp/video") ||
           under(L"/video") || under(L"/my") || under(L"/home")) return Page::landing;
        return Page::other;
    }

    void observe(Page page,uint64_t now) {
        ++revision;
        if(page!=Page::target && page!=Page::nextTitle) end={};
        if(page==Page::login) visitedLogin=true;
        // A watch request may also land on /browse directly, without an
        // intermediate ProfilesGate navigation. Don't take over a viewer's
        // own navigation away from a working player.
        if(page==Page::login || page==Page::preview ||
           (page==Page::netflixHome && !openedPlayer)) login=true;
        pending=page;
        due=0;
        if(!login || loading) return;
        // Allow client-side redirects to finish and a fresh playback frame
        // to replace the login surface before capture is restarted.
        if(page==Page::target) due=now+200;
        else if((page==Page::landing || page==Page::nextTitle || (page==Page::preview && visitedLogin)) &&
                !returned && now>=retryAfter) due=now+500;
    }
public:
    enum class Action { none, returnToPlayer, resume };
    const std::wstring original;
    const PlaybackSite site;
    const std::wstring entry;
    explicit PlaybackNavigation(const std::wstring& url) : PlaybackNavigation(url,loginServiceFor(url)) {}
    PlaybackNavigation(const std::wstring& url,const LoginService* provider)
        : service(provider),root(url.substr(0,url.find(L'/',8))+L"/"),original(url),
          site(service?service->controlsFor(url):PlaybackSite::standard),
          entry(site==PlaybackSite::prime?url+L"?autoplay=1":url) {}
    bool signingIn() const {return login;}
    bool returningToPlayer() const {return login && (due || pending==Page::target);}
    bool hasDocument() const {return documentReady && !loading;}
    bool atPlayer() const {return !login && !loading && pending==Page::target;}
    uint64_t playerRevision() const {return atPlayer()?revision:0;}
    void clearPostplay() {
        if(site!=PlaybackSite::netflix) return;
        ++revision; // Discard in-flight observations when F2 hands control to the viewer.
        end={};
    }
    void reportPlayback(uint64_t check,double goal,std::wstring_view state) {
        if(site!=PlaybackSite::netflix || !check || check!=playerRevision() || goal<0) return;
        if(state==L"postplay") {
            if(end.reopening) return;
            end.showing=true;
            end.last=std::max(end.last,goal);
        } else if(state==L"ad" || state==L"content" || state==L"manual-rate") {
            end.showing=false;
        } else if(state==L"aligned" || state==L"called" || state==L"paused") {
            if(state==L"aligned") end={};
            end.showing=false;
            end.last=goal;
        }
    }
    // Only a fresh backward QR following a confirmed end screen may reopen
    // the approved title. Never navigate to a URL supplied by the page.
    bool rewindPostplay(double goal) {
        if(!end.showing || end.reopening || goal<0 || goal+1>=end.last ||
           login || loading || (pending!=Page::target && pending!=Page::nextTitle)) return false;
        end.showing=false;
        end.reopening=true;
        return true;
    }
    // Netflix shows its profile picker and the catalogue at the same URL.
    // Wait for the catalogue UI, ignoring results from a previous document.
    uint64_t beginHomeCheck(uint64_t now) {
        if(!login || loading || returned || due || pending!=Page::netflixHome ||
           now<nextHomeCheck || now<retryAfter) return 0;
        nextHomeCheck=now+500;
        return revision;
    }
    void homeReady(uint64_t check,uint64_t now) {
        if(check && check==revision && login && !loading && !returned && !due && pending==Page::netflixHome)
            due=now+500;
    }
    bool starting(std::wstring_view uri,uint64_t id) {
        auto page=classify(uri);
        if(page==Page::blocked) return false;
        navigationId=id;
        destination=page;
        loading=true;
        observe(page,0);
        return true;
    }
    void changed(std::wstring_view uri,uint64_t now) {
        observe(classify(uri),now);
    }
    void completed(uint64_t id,bool success,std::wstring_view uri,uint64_t now) {
        if(id!=navigationId) return;
        loading=false;
        documentReady=true; // A failed navigation also has a browser error page.
        if(success) playerDocument=destination==Page::target;
        const auto page=success?classify(uri):Page::other;
        if(page==Page::target) openedPlayer=true;
        observe(page,now);
    }
    Action poll(uint64_t now) {
        if(!due || now<due) return Action::none;
        due=0;
        // A login document that switched to the playback URL with pushState
        // has no document-start media observer. Load the QR once in that case.
        if(pending==Page::target) {
            if(playerDocument || refreshed) {
                login=visitedLogin=returned=refreshed=false;
                return Action::resume;
            }
            refreshed=true;
        }
        // If the service sends us straight back to login, leave the
        // operation window open instead of looping between login and home.
        returned=true;
        retryAfter=now+5000;
        return Action::returnToPlayer;
    }
};
