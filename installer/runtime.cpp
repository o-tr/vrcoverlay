// Resolve the runtime through Valve's client API without starting SteamVR.
// Setup invokes this x64 tool from its private temporary directory.
#include <windows.h>
#include <tlhelp32.h>
#include "vendor/openvr.h"
#include <filesystem>
#include <iostream>
#include <vector>

namespace fs=std::filesystem;

// A separate, idle SteamVR copy can leave its monitor open. It cannot
// hold the DLLs in this installation. Unknown locations fail closed.
bool thisMonitor(DWORD pid,const fs::path& directory) {
    auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process) return true;
    wchar_t path[4096]{};
    DWORD length=4096;
    const auto ok=QueryFullProcessImageNameW(process,0,path,&length);
    CloseHandle(process);
    return !ok || fs::equivalent(fs::path(path).parent_path(),directory);
}

bool busy(const fs::path& directory) {
    auto processes=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(processes==INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W item{};
    item.dwSize=sizeof(item);
    bool running=false;
    if(Process32FirstW(processes,&item)) {
        do {
            const auto exe=item.szExeFile;
            if(!_wcsicmp(exe,L"vrserver.exe") || !_wcsicmp(exe,L"vrcompositor.exe") ||
               !_wcsicmp(exe,L"overlaysync.exe") || !_wcsicmp(exe,L"vrcoverlay.exe") ||
               (!_wcsicmp(exe,L"vrmonitor.exe") && thisMonitor(item.th32ProcessID,directory))) {
                running=true;
                break;
            }
        } while(Process32NextW(processes,&item));
    } else running=true;
    CloseHandle(processes);
    return running;
}

// Reject an unrelated directory even if a filename happens to match.
bool matchesBinary(const fs::path& file,const wchar_t* field,const wchar_t* expectedValue) {
    const auto size=GetFileVersionInfoSizeW(file.c_str(),nullptr);
    if(!size || size>1024*1024) return false;
    std::vector<BYTE> data(size);
    if(!GetFileVersionInfoW(file.c_str(),0,size,data.data())) return false;
    struct Translation {WORD language,codepage;};
    Translation* tr=nullptr;
    UINT bytes{};
    if(!VerQueryValueW(data.data(),L"\\VarFileInfo\\Translation",reinterpret_cast<void**>(&tr),&bytes)) return false;
    for(UINT i=0;i<bytes/sizeof(*tr);++i) {
        auto matches=[&](const wchar_t* key,const wchar_t* expected) {
            wchar_t query[100]{};
            swprintf_s(query,L"\\StringFileInfo\\%04x%04x\\%s",tr[i].language,tr[i].codepage,key);
            wchar_t* value=nullptr;
            UINT length{};
            return VerQueryValueW(data.data(),query,reinterpret_cast<void**>(&value),&length) &&
                   length && !_wcsicmp(value,expected);
        };
        if(matches(field,expectedValue) &&
           matches(L"OriginalFilename",file.filename().c_str())) return true;
    }
    return false;
}

bool valveBinary(const fs::path& file) {
    return matchesBinary(file,L"CompanyName",L"Valve Corporation");
}

int wmain(int argc,wchar_t** argv) try {
    if(argc==3 && !wcscmp(argv[1],L"--busy")) return busy(argv[2])?2:0;
    if(argc==3 && !wcscmp(argv[1],L"--previous"))
        return matchesBinary(fs::path(argv[2])/L"vrcoverlay.exe",L"ProductName",L"VRCOverlay")?0:1;
    if(argc!=1) return 1;
    char runtime[4096]{};
    uint32_t needed{};
    if(!vr::VR_GetRuntimePath(runtime,sizeof(runtime),&needed) || needed>sizeof(runtime) || !*runtime) return 1;
    auto dir=fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(runtime)))/L"bin/win64";
    if(!dir.is_absolute() || !dir.has_root_name() || dir.root_name().wstring().size()!=2 ||
       !valveBinary(dir/L"vrcompositor.exe") || !valveBinary(dir/L"vrserver.exe") ||
       !valveBinary(dir/L"vrpathreg.exe")) return 1;
    const auto path=dir.lexically_normal().make_preferred().u8string();
    std::cout.write(reinterpret_cast<const char*>(path.data()),path.size())<<'\n';
    return 0;
} catch(...) {return 1;}
