#pragma once
#include "login-services.h"
#include <cstdint>
#include <string>

// Top-level navigation only. Build the entry URL from the policy-checked QR.
// Never copy a return URL out of an authentication query.
class PlaybackNavigation {
    enum class Page { blocked, other, login, landing, target };
    const LoginService* service;
    std::wstring root;
    uint64_t navigationId{},due{},retryAfter{};
    bool loading=false,login=false,returned=false,playerDocument=false,refreshed=false;
    Page destination=Page::other;
    Page pending=Page::other;

    Page classify(std::wstring_view url) const {
        const bool local=url.starts_with(root);
        if(!local && (!service || !service->permits(url))) return Page::blocked;
        const auto withoutHash=url.substr(0,url.find(L'#'));
        const auto resource=withoutHash.substr(0,withoutHash.find(L'?'));
        if((original.find(L'?')==original.npos ? resource : withoutHash)==original)
            return Page::target;
        if(!service) return Page::other;
        auto path=resource.substr(resource.find(L'/',8));
        // Prime Video also uses /-/ja/ and /-/en/ paths.
        if(path.starts_with(L"/-/") && path.find(L'/',3)!=path.npos)
            path.remove_prefix(path.find(L'/',3));
        if(root==L"https://www.netflix.com/" && path.size()>3 && path[3]==L'/' &&
           path[1]>=L'a' && path[1]<=L'z' && path[2]>=L'a' && path[2]<=L'z')
            path.remove_prefix(3);
        const auto under=[path](std::wstring_view prefix) {
            return path.starts_with(prefix) && (path.size()==prefix.size() || path[prefix.size()]=='/');
        };
        if(!local) {
            if(url.starts_with(L"https://account.nicovideo.jp/")) return Page::login;
            if(under(L"/ap") || under(L"/gp/sign-in")) return Page::login;
            return Page::blocked;
        }
        if(under(L"/login") || under(L"/signin") || under(L"/sign-in") || under(L"/auth") ||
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
        if(page==Page::login) login=true;
        pending=page;
        due=0;
        if(!login || loading) return;
        // Allow client-side redirects to finish and a fresh playback frame
        // to replace the login surface before capture is restarted.
        if(page==Page::target) due=now+200;
        else if(page==Page::landing && !returned && now>=retryAfter) due=now+500;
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
    bool atPlayer() const {return !login && !loading && pending==Page::target;}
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
        if(success) playerDocument=destination==Page::target;
        observe(success?classify(uri):Page::other,now);
    }
    Action poll(uint64_t now) {
        if(!due || now<due) return Action::none;
        due=0;
        // A login document that switched to the playback URL with pushState
        // has no document-start media observer. Load the QR once in that case.
        if(pending==Page::target) {
            if(playerDocument || refreshed) {
                login=returned=refreshed=false;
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
