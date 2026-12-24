#pragma once
#include "url-policy.h"
#include <algorithm>
#include <string_view>

struct LoginService {
    const wchar_t* label;
    std::string_view playbackRoot;
    const wchar_t* page;
    std::wstring_view alternateRoot{};

    bool enabled(const anchor::UrlPolicy& policy) const {
        return std::any_of(policy.patterns().begin(),policy.patterns().end(),
            [&](const auto& rule){return rule.starts_with(playbackRoot);});
    }

    // Only the desktop login window can follow these additional sign-in redirects.
    bool permits(std::wstring_view url) const {
        const std::wstring_view entry=page;
        return url.starts_with(entry.substr(0,entry.find(L'/',8)+1)) ||
               (!alternateRoot.empty() && url.starts_with(alternateRoot));
    }
};

inline constexpr LoginService loginServices[]{
    {L"Netflix","https://www.netflix.com/",L"https://www.netflix.com/login"},
    {L"Prime Video","https://www.primevideo.com/",L"https://www.primevideo.com/-/ja/",L"https://www.amazon.com/"},
    {L"Amazon.co.jp","https://www.amazon.co.jp/",L"https://www.amazon.co.jp/gp/video/storefront/"},
    {L"ABEMA","https://abema.tv/",L"https://abema.tv/account"},
    {L"ニコニコ動画","https://www.nicovideo.jp/",L"https://account.nicovideo.jp/login",L"https://www.nicovideo.jp/"}
};
