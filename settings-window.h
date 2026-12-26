#pragma once
#include "login-services.h"
#include "viewer-settings.h"
#include <windows.h>
#include <filesystem>

inline constexpr UINT viewerSettingsSaved=WM_APP+8;

struct SettingsWindow {
    SettingsWindow(const anchor::UrlPolicy& policy,std::filesystem::path path,unsigned playerTimeout=0);
    ~SettingsWindow();
    SettingsWindow(const SettingsWindow&)=delete;
    SettingsWindow& operator=(const SettingsWindow&)=delete;

    static std::filesystem::path localPath();
    void open(HWND owner,bool show=true);
    void reload();
    void allowLogin(bool allowed);
    HWND window{};
    ViewerSettings values;
    const LoginService* requested{};

private:
    const anchor::UrlPolicy& policy;
    std::filesystem::path path;
    unsigned playerTimeout;
    HFONT heading{};
    int invalidField{};
    bool filling=false;
    bool expanded=true,editing=false,invalid=false,error=false,loginAllowed=true;
    static INT_PTR CALLBACK dialog(HWND,UINT,WPARAM,LPARAM);
    void updateLoginButtons();
    void fill(const ViewerSettings& settings);
    void expand(bool show);
    void status(const wchar_t* message,bool failed=false);
    bool validate(ViewerSettings& draft);
    void save();
};
