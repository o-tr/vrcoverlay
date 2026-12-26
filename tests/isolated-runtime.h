#pragma once
#include <windows.h>
#include <cwchar>
#include <filesystem>

namespace test {
// Both optional fixtures are inert outside a session prepared by nullvr.ps1.
// Check the actual host executable, runtime, private config and test nonce.
inline bool isolatedRuntime(const wchar_t* host) noexcept {
    wchar_t exe[1024]{},root[1024]{},config[1024]{},runtime[1024]{},session[33]{};
    auto valid=[](DWORD n){return n && n<1024;};
    if(GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_SESSION",session,33)!=32 ||
       wcsspn(session,L"0123456789abcdef")!=32 ||
       !valid(GetModuleFileNameW(nullptr,exe,1024)) ||
       !valid(GetEnvironmentVariableW(L"VR_OVERLAY_TEST_ROOT",root,1024)) ||
       !valid(GetEnvironmentVariableW(L"VR_PATHREG_OVERRIDE",config,1024)) ||
       !valid(GetEnvironmentVariableW(L"VR_RUNTIME_PATH",runtime,1024))) return false;
    try {
        namespace fs=std::filesystem;
        const fs::path dir(root);
        const auto copy=dir.parent_path()/L"runtime";
        return dir.is_absolute() && dir.filename()==L"null-test" &&
               dir.parent_path().filename()==L"motion-test" &&
               fs::path(config)==dir/L"openvrpaths.vrpath" && fs::path(runtime)==copy &&
               fs::path(exe)==copy/L"bin/win64"/host;
    } catch(...) {return false;}
}
} // namespace test
