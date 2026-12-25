#pragma once
#include "url-policy.h"
#include <algorithm>
#include <string_view>

enum class PlaybackSite { standard, prime, nico };

struct LoginService {
    const wchar_t* label;
    std::string_view playbackRoot;
    const wchar_t* page;
    std::wstring_view alternateRoot{};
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
        const auto alphabet=controls==PlaybackSite::nico ? L"0123456789" :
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

    // The dedicated login window can follow either origin. During playback
    // only specific sign-in routes on an additional origin are accepted.
    bool permits(std::wstring_view url) const {
        const std::wstring_view entry=page;
        return url.starts_with(entry.substr(0,entry.find(L'/',8)+1)) ||
               (!alternateRoot.empty() && url.starts_with(alternateRoot));
    }
};

inline constexpr LoginService loginServices[]{
    {L"Netflix","https://www.netflix.com/",L"https://www.netflix.com/login"},
    {L"Prime Video","https://www.primevideo.com/",L"https://www.primevideo.com/-/ja/",L"https://www.amazon.com/",
        PlaybackSite::prime,L"detail/",L"-/ja/detail/"},
    {L"Amazon.co.jp","https://www.amazon.co.jp/",L"https://www.amazon.co.jp/gp/video/storefront/",{},
        PlaybackSite::prime,L"gp/video/detail/"},
    {L"ABEMA","https://abema.tv/",L"https://abema.tv/account"},
    {L"ニコニコ動画","https://www.nicovideo.jp/",L"https://account.nicovideo.jp/login",L"https://www.nicovideo.jp/",
        PlaybackSite::nico,L"watch/sm",L"watch/so"}
};

inline const LoginService* loginServiceFor(std::wstring_view playback) {
    for(const auto& service:loginServices) if(service.owns(playback)) return &service;
    return nullptr;
}
