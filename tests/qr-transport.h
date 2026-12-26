#pragma once

namespace localTest {
inline constexpr wchar_t origin[]=L"https://qr.overlaysync.test";
inline constexpr wchar_t page[]=L"https://qr.overlaysync.test/index.html";
// Only used by the probe. Map this reserved host to the two fixture files
// without a network server, TLS configuration or a signed-in profile.
inline void prepare(WebPlayer& web,const fs::path& appDir) {
    auto dir=appDir/L"tests/qr-transport";
    if(!fs::is_regular_file(dir/L"index.html") || !fs::is_regular_file(dir/L"clock.mp4"))
        throw std::runtime_error("Missing QR transport fixture");
    web.prepare(true);
    Microsoft::WRL::ComPtr<ICoreWebView2_3> mapping;
    check_hresult(web.view.As(&mapping));
    check_hresult(mapping->SetVirtualHostNameToFolderMapping(
        L"qr.overlaysync.test",dir.c_str(),COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY));
}
}
