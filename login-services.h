#pragma once
#include "url-policy.h"
#include <algorithm>
#include <string_view>

enum class PlaybackSite { standard, prime, nico, abema, netflix };

struct LoginService {
    const wchar_t* label;
    std::string_view playbackRoot;
    const wchar_t* page;
    PlaybackSite controls=PlaybackSite::standard;
    std::wstring_view watchPath{},alternatePath{};

    bool owns(std::wstring_view url) const {
        return url.size()>=playbackRoot.size() && std::equal(playbackRoot.begin(),playbackRoot.end(),url.begin());
    }

    // A custom URL on a supported host may use the same sign-in flow.
    // Only the bundled watch paths opt into extra player controls.
    PlaybackSite controlsFor(std::wstring_view url) const {
        if(controls==PlaybackSite::standard || !owns(url)) return PlaybackSite::standard;
        const auto path=url.substr(playbackRoot.size());
        const bool numeric=controls==PlaybackSite::nico || controls==PlaybackSite::netflix;
        const auto alphabet=numeric ? L"0123456789" :
            L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
        for(auto prefix:{watchPath,alternatePath}) {
            if(!prefix.empty() && path.starts_with(prefix) && path.size()>prefix.size() &&
               path.find_first_not_of(alphabet,prefix.size())==path.npos) return controls;
        }
        return PlaybackSite::standard;
    }

    bool enabled(const anchor::UrlPolicy& policy) const {
        return std::any_of(policy.patterns().begin(),policy.patterns().end(),
            [&](const auto& rule){return rule.starts_with(playbackRoot);});
    }

    // Both the dedicated login view and playback use this origin policy.
    // PrimeVideo.com sends Japanese visitors to Amazon.co.jp for sign-in.
    bool permits(std::wstring_view url) const {
        const std::wstring_view entry=page;
        if(owns(url) || url.starts_with(entry.substr(0,entry.find(L'/',8)+1))) return true;
        if(playbackRoot!="https://www.primevideo.com/") return false;
        if(!url.starts_with(L"https://www.amazon.com/") && !url.starts_with(L"https://www.amazon.co.jp/"))
            return false;
        auto path=url.substr(url.find(L'/',8));
        path=path.substr(0,path.find_first_of(L"?#"));
        return path==L"/ap" || path.starts_with(L"/ap/") ||
               path==L"/gp/sign-in" || path.starts_with(L"/gp/sign-in/");
    }
};

inline constexpr LoginService loginServices[]{
    {L"Netflix","https://www.netflix.com/",L"https://www.netflix.com/login",PlaybackSite::netflix,L"watch/"},
    {L"Prime Video","https://www.primevideo.com/",L"https://www.primevideo.com/-/ja/",
        PlaybackSite::prime,L"detail/",L"-/ja/detail/"},
    {L"Amazon.co.jp","https://www.amazon.co.jp/",L"https://www.amazon.co.jp/gp/video/storefront/",
        PlaybackSite::prime,L"gp/video/detail/"},
    {L"ABEMA","https://abema.tv/",L"https://abema.tv/account",PlaybackSite::abema,L"video/episode/"},
    {L"ニコニコ動画","https://www.nicovideo.jp/",L"https://account.nicovideo.jp/login",
        PlaybackSite::nico,L"watch/sm",L"watch/so"}
};

inline const LoginService* loginServiceFor(std::wstring_view playback) {
    for(const auto& service:loginServices) if(service.owns(playback)) return &service;
    return nullptr;
}
