#pragma once
#include <wrl.h>
#include <WebView2EnvironmentOptions.h>
#include <memory>
#include <chrono>
#include <cmath>
#include "playback-clock.h"
#include "media-script.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

struct WebPlayer {
    using Controller = Microsoft::WRL::ComPtr<ICoreWebView2Controller>;
    Controller controller;
    Microsoft::WRL::ComPtr<ICoreWebView2> view;
    HWND window{};
    bool hidden=true;
    bool direct=false;
    bool qrMuted=false,previousMute=false;
    int contentSeconds=0;
    struct Feedback {
        ULONGLONG lastSent{},lastReceived{},request{};
        anchor::PlaybackTarget previous;
        bool confirmed=false;
        double drift{},rate=1;
        std::wstring state;
    };
    std::shared_ptr<Feedback> feedback;
    std::wstring target;
    static constexpr UINT toggleMessage=WM_APP+7;
    static constexpr DWORD transparent=WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TRANSPARENT;

    // WebView2 delivers completion callbacks on the creating STA.
    void initialize(const fs::path& profile) {
        using Microsoft::WRL::Callback;
        struct Init {
            HRESULT status=E_PENDING;
            Controller result;
        };
        auto state=std::make_shared<Init>();
        auto options=Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
        check_hresult(options->put_AdditionalBrowserArguments(
            L"--disable-gpu --disable-accelerated-video-decode"));
        auto ready=Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [state](HRESULT hr,ICoreWebView2Controller* c)->HRESULT {
                state->result=c;
                state->status=FAILED(hr) ? hr : (c ? S_OK : E_FAIL);
                return S_OK;
            });
        auto environment=Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [state,ready,host=window](HRESULT hr,ICoreWebView2Environment* env)->HRESULT {
                if(FAILED(hr) || !env || !IsWindow(host)) {
                    state->status=FAILED(hr) ? hr : E_ABORT;
                    return S_OK;
                }
                hr=env->CreateCoreWebView2Controller(host,ready.Get());
                if(FAILED(hr)) state->status=hr;
                return S_OK;
            });
        check_hresult(CreateCoreWebView2EnvironmentWithOptions(nullptr,profile.c_str(),options.Get(),environment.Get()));
        auto deadline=GetTickCount64()+30000;
        while(state->status==E_PENDING) {
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if(GetTickCount64()>deadline) throw std::runtime_error("WebView2 startup timed out");
            if(state->status==E_PENDING) MsgWaitForMultipleObjects(0,nullptr,FALSE,50,QS_ALLINPUT);
        }
        check_hresult(state->status);
        controller=state->result;
        check_hresult(controller->get_CoreWebView2(&view));
        RECT client{};
        GetClientRect(window,&client);
        check_hresult(controller->put_Bounds(client));
        check_hresult(controller->put_IsVisible(TRUE));
        EventRegistrationToken token{};
        check_hresult(controller->add_AcceleratorKeyPressed(
            Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
                [host=window](ICoreWebView2Controller*,ICoreWebView2AcceleratorKeyPressedEventArgs* e)->HRESULT {
                    UINT key{};
                    COREWEBVIEW2_KEY_EVENT_KIND kind{};
                    COREWEBVIEW2_PHYSICAL_KEY_STATUS physical{};
                    e->get_VirtualKey(&key);
                    e->get_KeyEventKind(&kind);
                    e->get_PhysicalKeyStatus(&physical);
                    if(key==VK_F2 && kind==COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN && !physical.WasKeyDown) {
                        e->put_Handled(TRUE);
                        PostMessageW(host,toggleMessage,0,0);
                    }
                    return S_OK;
                }).Get(),&token));
    }

    void toggle(HWND preview) {
        hidden=!hidden;
        auto style=GetWindowLongW(window,GWL_EXSTYLE);
        SetWindowLongW(window,GWL_EXSTYLE,hidden ? style|transparent : style&~transparent);
        if(hidden) {
            if(!SetLayeredWindowAttributes(window,0,0,LWA_ALPHA)) throw_last_error();
            if(preview) SetForegroundWindow(preview);
        } else {
            SetForegroundWindow(window);
            check_hresult(controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC));
        }
    }

    static fs::path profilePath(bool demo) {
        wchar_t local[MAX_PATH]{};
        check_hresult(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,0,local));
        auto profile=fs::path(local)/L"VRCOverlay"/(demo ? L"WebView2Demo" : L"WebView2");
        fs::create_directories(profile);
        return profile;
    }

    // A diagnostic host can install document-start observers before navigation.
    void prepare(bool demo) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        int w=std::min({1280L,work.right-work.left,(work.bottom-work.top)*16/9})/16*16;
        int h=w*9/16;
        window=CreateWindowExW(WS_EX_TOOLWINDOW|transparent,L"STATIC",L"VRCOverlay WebView2",WS_POPUP,
            (work.right+work.left-w)/2,(work.top+work.bottom-h)/2,w,h,
            nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window || !SetLayeredWindowAttributes(window,0,0,LWA_ALPHA)) throw_last_error();
        ShowWindow(window,SW_SHOWNOACTIVATE);
        initialize(profilePath(demo));
    }

    void enablePageMedia(const std::wstring& url) {
        winrt::Windows::Foundation::Uri uri(url);
        auto quote=[](const winrt::hstring& s) {
            return std::wstring(winrt::Windows::Data::Json::JsonValue::CreateStringValue(s).Stringify());
        };
        auto origin=url.substr(0,url.find(L'/',8));
        auto scope=L"location.origin==="+quote(winrt::hstring(origin));
        target=scope+L" && location.pathname==="+quote(uri.Path());
        if(!uri.Query().empty()) target+=L" && location.search==="+quote(uri.Query());
        auto js=L"if("+scope+L"){\n"+mediaSessionScript+L"\n}";
        auto result=std::make_shared<HRESULT>(E_PENDING);
        auto complete=Microsoft::WRL::Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [result](HRESULT hr,LPCWSTR)->HRESULT{*result=hr;return S_OK;});
        if(FAILED(view->AddScriptToExecuteOnDocumentCreated(js.c_str(),complete.Get()))) return;
        auto until=GetTickCount64()+3000;
        while(*result==E_PENDING && GetTickCount64()<until) {
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {TranslateMessage(&msg);DispatchMessageW(&msg);}
            if(*result==E_PENDING) MsgWaitForMultipleObjects(0,nullptr,FALSE,15,QS_ALLINPUT);
        }
        direct=SUCCEEDED(*result);
    }

    void releaseSync() {
        if(!feedback) return;
        feedback.reset();
        view->ExecuteScript(L"window.__vrcMediaTrial?.release()",nullptr);
    }

    // Mute this WebView without changing the site's player, the user's
    // preferred volume or any other application. Keep playback running.
    bool muteForMissingQr(bool mute) {
        if(mute==qrMuted) return true;
        Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
        if(!view || FAILED(view.As(&audio))) return false;
        BOOL current{};
        if(FAILED(audio->get_IsMuted(&current))) return false;
        if(mute) previousMute=current!=FALSE;
        const BOOL desired=mute || previousMute;
        if(current!=desired && FAILED(audio->put_IsMuted(desired))) return false;
        if(FAILED(audio->get_IsMuted(&current)) || current!=desired) return false;
        qrMuted=mute;
        std::wcout<<(mute?L"Player: QR missing, muted":L"Player: QR recovered, audio restored")<<std::endl;
        return true;
    }

    std::wstring syncStatus() const {
        if(!feedback) return L"  時刻待ち";
        const auto& f=*feedback;
        if(f.previous.motion==anchor::Motion::sample && f.confirmed) return L"  次のQR待ち";
        if(!f.lastReceived || GetTickCount64()-f.lastReceived>1600 || f.state==L"waiting")
            return L"  読込中";
        if(f.state==L"paused" || f.state==L"pause") return L"  一時停止";
        if(f.state==L"ad") return L"  広告中  同期待機";
        if(f.state==L"content") return L"  本編待ち";
        if(f.state==L"manual-rate") return L"  手動速度";
        if(f.state==L"unavailable") return L"  操作待ち";
        if(f.state==L"threw") return L"  再生操作エラー";
        if(f.state==L"called" || f.state==L"settling") return L"  同期中";
        wchar_t text[80]{};
        const auto mode=
            f.previous.motion==anchor::Motion::coast ? L"時刻推定中" : L"自動同期";
        swprintf_s(text,L"  %ls  %+.2fs  %.2f×",mode,f.drift,f.rate);
        return text;
    }

    void sync(anchor::PlaybackTarget goal) {
        if(!direct || goal.seconds<0) {releaseSync();return;}
        auto now=GetTickCount64();
        if(!feedback) feedback=std::make_shared<Feedback>();
        auto& f=*feedback;
        using anchor::Motion;
        const bool changed=f.previous.motion!=goal.motion || std::abs(f.previous.seconds-goal.seconds)>1.5;
        const bool oneShot=goal.motion==Motion::sample;
        if(!changed && goal.seconds==f.previous.seconds && oneShot && f.confirmed) return;
        if(!changed && now-f.lastSent<250) return;
        f.lastSent=now;
        f.previous=goal;
        f.confirmed=false;
        auto request=++f.request;
        auto motion=goal.motion==Motion::running?L"running":goal.motion==Motion::coast?L"coast":
            goal.motion==Motion::paused?L"paused":L"sample";
        // Wall time is used only for the short inter-process dispatch delay.
        // All board timing and rate limits use monotonic clocks.
        auto sent=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        auto expr=L"("+target+L") ? window.__vrcMediaTrial?.align("+std::to_wstring(goal.seconds)+
            L",'"+motion+L"',"+std::to_wstring(sent)+
            L","+std::to_wstring(contentSeconds)+L") : window.__vrcMediaTrial?.release(true)";
        auto done=Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [state=std::weak_ptr<Feedback>(feedback),request,goal,now,motion](HRESULT hr,LPCWSTR data)->HRESULT {
                auto response=state.lock();
                if(!response || response->request!=request || FAILED(hr) || !data) return S_OK;
                using namespace winrt::Windows::Data::Json;
                try {
                    JsonArray a{nullptr};
                    if(!JsonArray::TryParse(data,a) || a.Size()!=5) return S_OK;
                    response->lastReceived=GetTickCount64();
                    response->state=a.GetStringAt(0);
                    response->confirmed=response->state==L"aligned";
                    if(a.GetAt(1).ValueType()==JsonValueType::Number) {
                        response->drift=a.GetNumberAt(1)-a.GetNumberAt(4);
                        response->rate=a.GetNumberAt(2);
                    }
                    std::wcout<<L"Media Session target="<<std::to_wstring(goal.seconds)<<L"s player="<<data
                        <<L" sent_ms="<<now<<L" recv_ms="<<response->lastReceived
                        <<L" motion="<<motion<<L" qr_age_ms="<<goal.observationAgeMs<<std::endl;
                } catch(const winrt::hresult_error&) {}
                return S_OK;
            });
        view->ExecuteScript(expr.c_str(),done.Get());
    }

    template<class Allow>
    void restrictNavigation(Allow allow) {
        using Microsoft::WRL::Callback;
        EventRegistrationToken token{};
        check_hresult(view->add_NavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>(
                [allow](ICoreWebView2*,ICoreWebView2NavigationStartingEventArgs* e)->HRESULT {
                    LPWSTR destination=nullptr;
                    bool permitted=SUCCEEDED(e->get_Uri(&destination)) && destination &&
                                   allow(std::wstring_view(destination));
                    CoTaskMemFree(destination);
                    return permitted?S_OK:e->put_Cancel(TRUE);
                }).Get(),&token));
        check_hresult(view->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* e)->HRESULT {
                    return e->put_Handled(TRUE);
                }).Get(),&token));
    }

    HWND start(const std::wstring& url) {
        if(!url.starts_with(L"https://")) throw std::runtime_error("Expected an HTTPS QR URL");
        if(!window) prepare(false);
        // The QR is checked against the full URL policy before startup.
        const auto root=url.substr(0,url.find(L'/',8))+L"/";
        restrictNavigation([root](std::wstring_view url){return url.starts_with(root);});
        enablePageMedia(url);
        check_hresult(view->Navigate(url.c_str()));
        return window;
    }

    ~WebPlayer() {
        if(controller) controller->Close();
        if(window && IsWindow(window)) DestroyWindow(window);
    }
};
