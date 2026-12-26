#pragma once
#include <wrl.h>
#include <WebView2EnvironmentOptions.h>
#include <memory>
#include <optional>
#include <chrono>
#include <cmath>
#include "playback-clock.h"
#include "playback-navigation.h"
#include "playback-notice.h"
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
    std::shared_ptr<PlaybackNavigation> navigation;
    struct EpisodeFrame {double left{},top{},width{},height{};};
    struct Viewport {RECT bounds;double zoom;uint64_t revision;};
    std::optional<Viewport> originalView;
    struct Startup {
        enum class Stage { waiting, pending, done, unmute, frame, resume };
        PlaybackSite site;
        ULONGLONG sent{};
        uint64_t revision{};
        Stage stage=Stage::waiting;
        bool needsInput=false;
        EpisodeFrame frame{};
        unsigned adjustments{};
    };
    std::shared_ptr<Startup> startup;
    bool interactionShown=false,autoOpened=false;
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

    void restoreView() {
        if(!originalView) return;
        const auto& v=*originalView;
        if(SUCCEEDED(controller->SetBoundsAndZoomFactor(v.bounds,v.zoom))) originalView.reset();
    }

    void toggle(HWND preview) {
        hidden=!hidden;
        if(!hidden) restoreView();
        if(!hidden && navigation) navigation->clearPostplay();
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
        const auto root=fs::path(local);
        auto profile=root/L"OverlaySync"/(demo ? L"WebView2Demo" : L"WebView2");
        // Reuse the installed playback profile in place. Never copy sign-in
        // data or expose it to the offline test host.
        if(!demo && !fs::exists(profile)) {
            auto previous=root/L"VRCOverlay"/L"WebView2";
            if(fs::is_directory(previous)) return previous;
        }
        fs::create_directories(profile);
        return profile;
    }

    // A diagnostic host can install document-start observers before navigation.
    void prepare(bool demo) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        int w=std::min({1280L,work.right-work.left,(work.bottom-work.top)*16/9})/16*16;
        int h=w*9/16;
        window=CreateWindowExW(WS_EX_TOOLWINDOW|transparent,L"STATIC",L"OverlaySync WebView2",WS_POPUP,
            (work.right+work.left-w)/2,(work.top+work.bottom-h)/2,w,h,
            nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window || !SetLayeredWindowAttributes(window,0,0,LWA_ALPHA)) throw_last_error();
        ShowWindow(window,SW_SHOWNOACTIVATE);
        initialize(profilePath(demo));
    }

    static std::wstring pageCondition(const std::wstring& url) {
        winrt::Windows::Foundation::Uri uri(url);
        auto quote=[](const winrt::hstring& s) {
            return std::wstring(winrt::Windows::Data::Json::JsonValue::CreateStringValue(s).Stringify());
        };
        auto origin=url.substr(0,url.find(L'/',8));
        auto condition=L"location.origin==="+quote(winrt::hstring(origin))+L" && location.pathname==="+quote(uri.Path());
        if(!uri.Query().empty()) condition+=L" && location.search==="+quote(uri.Query());
        return condition;
    }

    // Both the viewer and its offline probe install the same script before
    // navigation. The site comes from the approved QR, never from a redirect.
    void installPlayback(std::wstring condition,PlaybackSite site) {
        target=std::move(condition);
        const auto name=site==PlaybackSite::prime?L"prime":site==PlaybackSite::nico?L"nico":
                        site==PlaybackSite::abema?L"abema":site==PlaybackSite::netflix?L"netflix":L"standard";
        auto js=L"if("+target+L"){\n"+mediaSessionScript+L"('"+name+L"');\n}";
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
        if(direct && (site==PlaybackSite::prime || site==PlaybackSite::nico || site==PlaybackSite::abema))
            startup=std::make_shared<Startup>(site);
    }

    void releaseSync() {
        if(!feedback) return;
        feedback.reset();
        view->ExecuteScript(L"window.__vrcPlayback?.release()",nullptr);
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
        if(f.state==L"postplay") return L"  本編終了  巻き戻し待ち";
        if(f.state==L"content") return L"  本編待ち";
        if(f.state==L"manual-rate") return L"  手動速度";
        if(f.state==L"unavailable") return L"  操作待ち";
        if(f.state==L"threw") return L"  再生操作エラー";
        if(f.state==L"called" || f.state==L"media-seek" || f.state==L"settling") return L"  同期中";
        wchar_t text[80]{};
        const auto mode=
            f.previous.motion==anchor::Motion::coast ? L"時刻推定中" : L"自動同期";
        swprintf_s(text,L"  %ls  %+.2fs  %.2f×",mode,f.drift,f.rate);
        return text;
    }

    // Scale the current video rectangle into the original client area. Keep
    // the CSS viewport stable unless a high-DPI layout clips the player.
    bool fitEpisode(const EpisodeFrame& frame,uint64_t revision) {
        const auto [x,y,w,h]=frame;
        if(!(x>=0 && x<=.5 && y>=0 && y<=.5 && w>=.5 && w<=1.5 && h>=.5 && h<=1.5)) return false;
        RECT current{};
        double zoom{};
        if(FAILED(controller->get_Bounds(&current)) || FAILED(controller->get_ZoomFactor(&zoom))) return false;
        const auto base=originalView.value_or(Viewport{current,zoom,revision});
        const long width=base.bounds.right-base.bounds.left,height=base.bounds.bottom-base.bounds.top;
        if(width<=0 || height<=0 || base.revision!=revision) return false;
        const long cw=current.right-current.left,ch=current.bottom-current.top;
        if(cw<=0 || ch<=0) return false;
        const double sx=width/(w*cw),sy=height/(h*ch);
        if(std::abs(sx/sy-1)>.01) return false;
        const double scale=std::max(sx,sy);
        const long left=base.bounds.left+std::lround(width*.5-(x+w/2)*cw*scale);
        const long top=base.bounds.top+std::lround(height*.5-(y+h/2)*ch*scale);
        const RECT next{left,top,std::max(base.bounds.right,left+std::lround(cw*scale)),
                                 std::max(base.bounds.bottom,top+std::lround(ch*scale))};
        if(std::abs(current.left-next.left)<=1 && std::abs(current.top-next.top)<=1 &&
           std::abs(current.right-next.right)<=1 && std::abs(current.bottom-next.bottom)<=1) return false;
        if(FAILED(controller->SetBoundsAndZoomFactor(next,zoom*scale))) return false;
        originalView=base;
        return true;
    }

    void prepareSite() {
        if(!startup) return;
        using Stage=Startup::Stage;
        // F2 hands control to the viewer. Never undo a manual choice made
        // during startup, even if a script result is already in flight.
        if(!hidden && !startup->needsInput && navigation && navigation->atPlayer()) {
            startup.reset();
            return;
        }
        auto& setup=*startup;
        const auto now=GetTickCount64();
        const auto revision=navigation?navigation->playerRevision():0;
        const bool active=revision && (setup.needsInput || (!qrMuted && hidden));
        if(setup.stage==Stage::frame) {
            setup.stage=Stage::waiting;
            if(active && setup.revision==revision && now-setup.sent<500 &&
               (!fitEpisode(setup.frame,revision) || ++setup.adjustments>=3)) startup.reset();
            return;
        }
        if(setup.stage==Stage::done || setup.stage==Stage::unmute) {
            if(setup.stage==Stage::unmute && setup.site==PlaybackSite::prime && active &&
               setup.revision==revision && now-setup.sent<500) {
                // Amazon documents M as a toggle. Deliver a single key pair to
                // this WebView only, with no text input or system-wide keys.
                const auto down=view->CallDevToolsProtocolMethod(L"Input.dispatchKeyEvent",
                    LR"({"type":"rawKeyDown","key":"m","code":"KeyM","windowsVirtualKeyCode":77})",nullptr);
                const auto up=view->CallDevToolsProtocolMethod(L"Input.dispatchKeyEvent",
                    LR"({"type":"keyUp","key":"m","code":"KeyM","windowsVirtualKeyCode":77})",nullptr);
                std::wcout<<(SUCCEEDED(down) && SUCCEEDED(up) ? L"Player: requested Prime Video unmute" :
                    L"Player: Prime Video shortcut unavailable")<<std::endl;
            }
            startup.reset();
            return;
        }
        if(!active || setup.stage==Stage::pending || now-setup.sent<500) return;
        const auto expr=L"("+target+L") && window.__vrcPlayback?.preparePlayer("+
            (setup.needsInput?L"true":L"false")+L")";
        auto done=Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [weak=std::weak_ptr<Startup>(startup),route=navigation](HRESULT hr,LPCWSTR data)->HRESULT {
                auto s=weak.lock();
                if(!s) return S_OK;
                s->stage=Stage::waiting;
                if(FAILED(hr) || !data || route->playerRevision()!=s->revision) return S_OK;
                const std::wstring_view reply(data);
                if(reply==L"\"input\"" && s->site==PlaybackSite::abema) s->needsInput=true;
                else if(reply==L"\"resume\"" && s->needsInput) s->stage=Stage::resume;
                else if(s->site==PlaybackSite::abema && !s->needsInput && reply.starts_with(L"[\"frame\",")) {
                    using namespace winrt::Windows::Data::Json;
                    try {
                        JsonArray a{nullptr};
                        if(JsonArray::TryParse(data,a) && a.Size()==5) {
                            s->frame={a.GetNumberAt(1),a.GetNumberAt(2),a.GetNumberAt(3),a.GetNumberAt(4)};
                            s->stage=Stage::frame;
                        }
                    } catch(const winrt::hresult_error&) {}
                }
                else if(reply==L"\"unmute\"") s->stage=Stage::unmute;
                else if(reply==L"\"done\"" || reply==L"\"fullscreen\"") s->stage=Stage::done;
                return S_OK;
            });
        setup.stage=Stage::pending;
        setup.revision=revision;
        setup.sent=now;
        if(FAILED(view->ExecuteScript(expr.c_str(),done.Get()))) setup.stage=Stage::waiting;
    }

    void sync(anchor::PlaybackTarget goal) {
        if(originalView && (!navigation || navigation->playerRevision()!=originalView->revision)) restoreView();
        if(needsInteraction()) {feedback.reset();return;}
        if(direct && startup) prepareSite();
        if(!direct || goal.seconds<0) {releaseSync();return;}
        auto now=GetTickCount64();
        const auto route=hidden && !qrMuted && navigation && navigation->site==PlaybackSite::netflix
            ? navigation : nullptr;
        if(route && route->rewindPostplay(goal.freshQr())) {
            feedback.reset();
            std::wcout<<(SUCCEEDED(view->Navigate(route->entry.c_str()))?
                L"Player: reopening original title after postplay":L"Player: could not reopen original title")<<std::endl;
            return;
        }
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
        auto expr=L"("+target+L") ? window.__vrcPlayback?.align("+std::to_wstring(goal.seconds)+
            L",'"+motion+L"',"+std::to_wstring(sent)+
            L","+std::to_wstring(contentSeconds)+L") : window.__vrcPlayback?.release(true)";
        const auto revision=route ? route->playerRevision() : 0;
        auto done=Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [state=std::weak_ptr<Feedback>(feedback),request,goal,now,motion,route,revision](HRESULT hr,LPCWSTR data)->HRESULT {
                auto response=state.lock();
                if(!response || response->request!=request || FAILED(hr) || !data) return S_OK;
                using namespace winrt::Windows::Data::Json;
                try {
                    JsonArray a{nullptr};
                    if(!JsonArray::TryParse(data,a) || a.Size()!=5) return S_OK;
                    response->lastReceived=GetTickCount64();
                    response->state=a.GetStringAt(0);
                    if(route && revision) route->reportPlayback(revision,goal.freshQr(),response->state);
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
                    UINT64 id{};
                    bool permitted=SUCCEEDED(e->get_NavigationId(&id)) &&
                                   SUCCEEDED(e->get_Uri(&destination)) && destination &&
                                   allow(std::wstring_view(destination),id);
                    CoTaskMemFree(destination);
                    return permitted?S_OK:e->put_Cancel(TRUE);
                }).Get(),&token));
        check_hresult(view->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* e)->HRESULT {
                    return e->put_Handled(TRUE);
                }).Get(),&token));
    }

    bool needsInteraction() const {
        return (navigation && navigation->signingIn()) || (startup && startup->needsInput);
    }

    // Checked only before starting (or resuming) capture. A buffering event
    // during playback must never cover a paused picture or an ongoing seek.
    PlaybackNotice beforeCapture(ULONGLONG waited) const {
        using enum PlaybackNotice;
        if(navigation && navigation->signingIn())
            return navigation->returningToPlayer() ? loading : signIn;
        if(startup && startup->needsInput) return survey;
        // The initial browser surface can be entirely blank. Let a real
        // media observation through early, including a preroll. Bound the
        // wait for slow pages, missing observers and manual play buttons.
        if(!hidden || waited>=10000 || !navigation) return none;
        if(feedback && !feedback->state.empty() && feedback->state!=L"waiting") return none;
        if(!navigation->hasDocument()) return loading;
        if(navigation->atPlayer() && navigation->site!=PlaybackSite::standard && feedback && waited<5000)
            return loading;
        return none;
    }

    // Observe only the top-level URL. Authentication stays in this WebView
    // so the site's own redirects, form submissions and challenges survive.
    void watchNavigation(const std::shared_ptr<PlaybackNavigation>& route) {
        using Microsoft::WRL::Callback;
        navigation=route;
        restrictNavigation([route](std::wstring_view uri,UINT64 id){return route->starting(uri,id);});
        EventRegistrationToken token{};
        check_hresult(view->add_SourceChanged(
            Callback<ICoreWebView2SourceChangedEventHandler>(
                [route](ICoreWebView2* sender,ICoreWebView2SourceChangedEventArgs*)->HRESULT {
                    LPWSTR source=nullptr;
                    if(SUCCEEDED(sender->get_Source(&source)) && source)
                        route->changed(source,GetTickCount64());
                    CoTaskMemFree(source);
                    return S_OK;
                }).Get(),&token));
        check_hresult(view->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [route](ICoreWebView2* sender,ICoreWebView2NavigationCompletedEventArgs* e)->HRESULT {
                    UINT64 id{};
                    if(FAILED(e->get_NavigationId(&id))) return S_OK;
                    BOOL ok=FALSE;
                    e->get_IsSuccess(&ok);
                    Microsoft::WRL::ComPtr<ICoreWebView2NavigationCompletedEventArgs2> http;
                    int status{};
                    if(SUCCEEDED(e->QueryInterface(IID_PPV_ARGS(&http))) &&
                       SUCCEEDED(http->get_HttpStatusCode(&status)) && status>=400) ok=FALSE;
                    LPWSTR source=nullptr;
                    if(FAILED(sender->get_Source(&source)) || !source) ok=FALSE;
                    route->completed(id,ok!=FALSE,source?source:L"",GetTickCount64());
                    CoTaskMemFree(source);
                    return S_OK;
                }).Get(),&token));
    }

    // Change focus and navigate outside WebView callbacks. Respect F2 if
    // the user already had the controls open or hides them during sign-in.
    void updateInteraction(HWND preview) {
        if(!navigation || !needsInteraction()) return;
        using Action=PlaybackNavigation::Action;
        const auto now=GetTickCount64();
        if(auto check=navigation->beginHomeCheck(now)) {
            auto ready=Microsoft::WRL::Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                [route=navigation,check](HRESULT hr,LPCWSTR value)->HRESULT {
                    if(SUCCEEDED(hr) && value && std::wstring_view(value)==L"true")
                        route->homeReady(check,GetTickCount64());
                    return S_OK;
                });
            view->ExecuteScript(netflixCatalogueScript,ready.Get());
        }
        auto action=navigation->poll(now);
        if(startup && startup->needsInput) {
            if(navigation->signingIn()) startup.reset();
            else if(startup->stage==Startup::Stage::resume && navigation->atPlayer()) {
                startup->needsInput=false;
                startup->stage=Startup::Stage::waiting;
                action=Action::resume;
            }
            else if(startup->stage==Startup::Stage::done || !navigation->atPlayer()) {
                startup.reset();
                action=Action::resume;
            } else prepareSite();
        }
        if(action==Action::resume) {
            if(autoOpened && !hidden) toggle(preview);
            interactionShown=autoOpened=false;
            return;
        }
        if(!interactionShown) {
            interactionShown=true;
            autoOpened=hidden;
            if(autoOpened) toggle(preview);
        }
        if(action==Action::returnToPlayer && FAILED(view->Navigate(navigation->entry.c_str())))
            std::wcout<<L"Player: could not reopen playback page"<<std::endl;
    }

    HWND start(const std::wstring& url) {
        if(!url.starts_with(L"https://")) throw std::runtime_error("Expected an HTTPS QR URL");
        if(!window) prepare(false);
        // The QR is checked against the full URL policy before startup.
        watchNavigation(std::make_shared<PlaybackNavigation>(url));
        installPlayback(pageCondition(url),navigation->site);
        check_hresult(view->Navigate(navigation->entry.c_str()));
        return window;
    }

    ~WebPlayer() {
        if(controller) controller->Close();
        if(window && IsWindow(window)) DestroyWindow(window);
    }
};
