#include <windows.h>
#include <tlhelp32.h>
#include "vendor/openvr.h"
#include <d3d11.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <iostream>
#include <vector>
#include <cmath>
#include <algorithm>
#include <io.h>
#include <fcntl.h>

using namespace winrt;
using namespace winrt::Windows::Graphics;
using namespace Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace Direct3D11;
using Texture = com_ptr<ID3D11Texture2D>;

#include "crop.h"
#include <filesystem>
#include <shlobj.h>
namespace fs=std::filesystem;
#include "webplayer.h"
#include "tests/qr-transport.h"
#include "tracking.h"
#include "preview.h"
#include "settings-window.h"

// Avoid loading the OpenVR client repeatedly while the headset is offline.
// Only a compositor in this Windows session can supply the scene textures.
bool compositorRunning() {
    DWORD session{};
    if(!ProcessIdToSessionId(GetCurrentProcessId(),&session)) return false;
    auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE) return false;
    winrt::handle processes{snapshot};
    PROCESSENTRY32W entry{};
    entry.dwSize=sizeof(entry);
    if(!Process32FirstW(processes.get(),&entry)) return false;
    do {
        DWORD other{};
        if(!_wcsicmp(entry.szExeFile,L"vrcompositor.exe") &&
           ProcessIdToSessionId(entry.th32ProcessID,&other) && other==session) return true;
    } while(Process32NextW(processes.get(),&entry));
    return false;
}

struct Overlay {
    vr::VROverlayHandle_t handle{};
    vr::IVRSystem* system=nullptr;
    com_ptr<IDXGIAdapter> adapter;
    Texture texture,noticeTexture;
    PlaybackNotice currentNotice=PlaybackNotice::none;

    void check(vr::EVROverlayError error) {
        if(error) throw std::runtime_error(vr::VROverlay()->GetOverlayErrorNameFromEnum(error));
    }
    bool shown=false;
    bool connect() {
        // The compositor can exit between the check and VR_Init. Background
        // is the OpenVR mode that never starts or keeps SteamVR running.
        vr::EVRInitError error{};
        system=vr::VR_Init(&error,vr::VRApplication_Background);
        if(!system) {
            if(error==vr::VRInitError_Init_NoServerForBackgroundApp ||
               error==vr::VRInitError_Init_ShuttingDown || error==vr::VRInitError_Init_Retry ||
               error==vr::VRInitError_IPC_ConnectFailed || error==vr::VRInitError_IPC_CompositorConnectFailed)
                return false;
            throw std::runtime_error(vr::VR_GetVRInitErrorAsEnglishDescription(error));
        }
        if(!vr::VRCompositor() || !vr::VROverlay()) {
            vr::VR_Shutdown();
            system=nullptr;
            return false;
        }
        int32_t index=-1;
        system->GetDXGIOutputInfo(&index);
        if(index>=0) {
            com_ptr<IDXGIFactory1> dxgi;
            check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(dxgi.put())));
            check_hresult(dxgi->EnumAdapters(index,adapter.put()));
        }
        auto api=vr::VROverlay();
        check(api->CreateOverlay("overlaysync.phase0","OverlaySync",&handle));
        check(api->SetOverlayFlag(handle,vr::VROverlayFlags_IgnoreTextureAlpha,true));
        return true;
    }
    void hide() {
        if(shown) check(vr::VROverlay()->HideOverlay(handle));
        shown=false;
    }
    static Texture surface(ID3D11Device* dev,UINT width,UINT height,const uint32_t* pixels=nullptr) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width=width; d.Height=height;
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
        D3D11_SUBRESOURCE_DATA data{pixels,width*4,0};
        Texture result;
        check_hresult(dev->CreateTexture2D(&d,pixels?&data:nullptr,result.put()));
        return result;
    }
    void update(ID3D11Device* dev,ID3D11DeviceContext* ctx,ID3D11Texture2D* src,const D3D11_BOX& box) {
        if(!texture) texture=surface(dev,box.right-box.left,box.bottom-box.top);
        ctx->CopySubresourceRegion(texture.get(),0,0,0,0,src,0,&box);
    }
    void submit(ID3D11DeviceContext* ctx,ID3D11Texture2D* image) {
        ctx->Flush();
        vr::Texture_t t{image,vr::TextureType_DirectX,vr::ColorSpace_Gamma};
        check(vr::VROverlay()->SetOverlayTexture(handle,&t));
        if(!shown) check(vr::VROverlay()->ShowOverlay(handle));
        shown=true;
    }
    void present(ID3D11DeviceContext* ctx) {
        submit(ctx,texture.get());
        noticeTexture=nullptr;
        currentNotice=PlaybackNotice::none;
    }
    void notice(ID3D11Device* dev,ID3D11DeviceContext* ctx,PlaybackNotice value) {
        // Never use a status card as a cached video frame or preview buffer.
        if(currentNotice!=value) {
            auto pixels=Preview::noticePixels(value);
            if(pixels.empty()) {hide();return;}
            noticeTexture=surface(dev,Preview::noticeWidth,Preview::noticeHeight,pixels.data());
            currentNotice=value;
        } else if(shown) return;
        submit(ctx,noticeTexture.get());
    }
    ~Overlay() {
        if(handle) vr::VROverlay()->DestroyOverlay(handle);
        if(system) vr::VR_Shutdown();
    }
};

void fitPreview(HWND wnd,SizeInt32 s) {
    float scale=std::min({1.f,960.f/s.Width,540.f/s.Height});
    RECT r{0,0,LONG(s.Width*scale),LONG(s.Height*scale)};
    AdjustWindowRect(&r,WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,FALSE);
    SetWindowPos(wnd,nullptr,0,0,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOZORDER);
}

// A central patch can stay completely static while a scene is moving.
// Sample a coarse grid across the displayed frame in diagnostic mode.
struct Probe {
    Texture staging;
    UINT sampleWidth{},sampleHeight{};
    int previous[256*144]{};
    int samples=0, changed=0, lit=0;
    void measure(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* target,
                 UINT width, UINT height) {
        if(width<256 || height<144) return;
        if(!staging || width!=sampleWidth || height!=sampleHeight) {
            staging=nullptr;
            sampleWidth=width; sampleHeight=height;
            D3D11_TEXTURE2D_DESC d{};
            target->GetDesc(&d);
            d.Width=width; d.Height=height;
            d.Usage=D3D11_USAGE_STAGING;
            d.BindFlags=d.MiscFlags=0;
            d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            check_hresult(dev->CreateTexture2D(&d,nullptr,staging.put()));
        }
        ctx->CopyResource(staging.get(),target);
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&m));
        int bright=0, diff=0, peak=0;
        for(int j=0;j<144;++j) {
            const auto y=(2*j+1)*height/(2*144);
            auto row=static_cast<BYTE*>(m.pData)+y*m.RowPitch;
            for(int i=0;i<256;++i) {
                const auto x=(2*i+1)*width/(2*256);
                auto p=row+4*x;
                int v=(p[0]+2*p[1]+p[2])/4;
                int& old=previous[j*256+i];
                diff+=std::abs(v-old)>4;
                bright+=v>16;
                peak=std::max(peak,v);
                old=v;
            }
        }
        ctx->Unmap(staging.get(),0);
        if(samples && diff>368) ++changed;
        if(bright>368) ++lit;
        std::wcout << ++samples << L" peak=" << peak << L" lit%=" << bright*100/36864
                   << L" changed%=" << (samples>1 ? diff*100/36864 : 0) << std::endl;
    }
};


struct WindowCapture {
    HWND source=nullptr;
    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    SizeInt32 size{};
    void capture(HWND target,const IDirect3DDevice& device) {
        source=target;
        if(!IsWindow(source) || IsIconic(source)) throw std::runtime_error("Invalid or minimized window");
        auto factory=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        check_hresult(factory->CreateForWindow(source,guid_of<GraphicsCaptureItem>(),put_abi(item)));
        size=item.Size();
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(device,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        session.StartCapture();
    }
    void close() {
        try {
            if(session) session.Close();
            if(pool) pool.Close();
        } catch(const hresult_error&) {}
        session=nullptr; pool=nullptr; item=nullptr; source=nullptr;
    }
    ~WindowCapture(){close();}
};

struct Player : WindowCapture {
    WebPlayer web;
    ULONGLONG waitingSince{};
    ~Player(){close();}
};

// Sleep until the next poll, but handle window messages immediately.
void waitInput(DWORD ms) {
    // Coarse Windows timeouts can add a whole VR frame at each handoff.
    // This timer only affects the viewer and is idle between active scans.
    if(ms<10) {
        static handle timer{CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                 TIMER_MODIFY_STATE|SYNCHRONIZE)};
        LARGE_INTEGER due{};
        due.QuadPart=-10000LL*ms;
        if(timer && SetWaitableTimer(timer.get(),&due,0,nullptr,nullptr,FALSE)) {
            HANDLE h=timer.get();
            if(MsgWaitForMultipleObjectsEx(1,&h,16,QS_ALLINPUT,MWMO_INPUTAVAILABLE)!=WAIT_FAILED) return;
        }
    }
    MsgWaitForMultipleObjectsEx(0,nullptr,ms,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
}

// Share the playback profile, but never capture a login window or install
// the playback scripts in it. Only a user action can start this view.
void openLogin(WebPlayer& web,HWND owner,const LoginService& service) {
    const auto started=GetTickCount64();
    WNDCLASSW wc{};
    wc.lpfnWndProc=DefWindowProcW;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=L"OverlaySyncLogin";
    wc.hbrBackground=GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon=LoadIconW(wc.hInstance,MAKEINTRESOURCEW(101));
    wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));
    if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) throw_last_error();
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if(!GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&monitor)) throw_last_error();
    auto& r=monitor.rcWork;
    const auto w=std::min(1160L,r.right-r.left),h=std::min(840L,r.bottom-r.top);
    const auto title=std::wstring(service.label)+L" にログイン  |  F2 または × で戻る";
    web.window=CreateWindowExW(0,wc.lpszClassName,(title+L"  |  ブラウザーを準備中").c_str(),WS_CAPTION|WS_SYSMENU,
        (r.left+r.right-w)/2,(r.top+r.bottom-h)/2,w,h,owner,nullptr,wc.hInstance,nullptr);
    if(!web.window) throw_last_error();
    ShowWindow(web.window,SW_SHOW);
    SetForegroundWindow(web.window);
    web.initialize(WebPlayer::profilePath(false));
    const auto ready=GetTickCount64();
    std::wcout<<L"Login: WebView2 ready elapsed_ms="<<ready-started<<std::endl;
    // Track the initial document, including HTTP redirects. Never log a
    // sign-in URL, a redirect target or the contents of a sign-in page.
    struct Load {std::wstring caption;UINT64 id{};bool finished=false;};
    auto load=std::make_shared<Load>();
    web.restrictNavigation([service,host=web.window,title,load](std::wstring_view uri,UINT64 id) {
        if(!service.permits(uri)) {
            load->id=0;
            SetWindowTextW(host,L"この移動先には対応していません  |  F2 または × で戻る");
            return false;
        }
        auto origin=uri.substr(0,uri.find(L'/',8));
        load->id=id;
        load->caption=title+L"  |  "+std::wstring(origin);
        SetWindowTextW(host,(load->caption+(load->finished?L"":L"  |  読み込み中")).c_str());
        return true;
    });
    EventRegistrationToken token{};
    check_hresult(web.view->add_NavigationCompleted(
        Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [load,ready,host=web.window](ICoreWebView2*,ICoreWebView2NavigationCompletedEventArgs* e)->HRESULT {
                UINT64 id{};
                if(load->finished || !load->id || FAILED(e->get_NavigationId(&id)) || id!=load->id) return S_OK;
                load->finished=true;
                BOOL ok=FALSE;
                e->get_IsSuccess(&ok);
                if(IsWindow(host)) SetWindowTextW(host,load->caption.c_str());
                std::wcout<<L"Login: navigation ms="<<GetTickCount64()-ready<<L" ok="<<ok<<std::endl;
                return S_OK;
            }).Get(),&token));
    check_hresult(web.view->Navigate(service.page));
    check_hresult(web.controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC));
}

// Service the same sign-in controls before and after connecting to SteamVR.
bool pumpViewer(Preview& preview,SettingsWindow& settings,std::unique_ptr<WebPlayer>& login,
                Player* player=nullptr,anchor::AnchorTracker* tracker=nullptr) {
    const auto wnd=preview.wnd ? preview.wnd : settings.window;
    if(!wnd) return false;
    settings.allowLogin(!player);
    MSG msg{};
    while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
        if(msg.message==WM_QUIT) return false;
        if(msg.hwnd==preview.wnd && msg.message==viewerSettingsSaved) {
            settings.reload();
            continue;
        }
        if(settings.window && IsDialogMessageW(settings.window,&msg)) continue;
        if(preview.key(msg)) continue;
        if(login && ((msg.hwnd==login->window && msg.message==WebPlayer::toggleMessage) ||
                     (msg.message==WM_KEYDOWN && msg.wParam==VK_F2 && msg.hwnd==login->window))) {
            auto owner=GetWindow(login->window,GW_OWNER);
            login.reset();
            SetForegroundWindow(IsWindow(owner)?owner:wnd);
            continue;
        }
        if(tracker && (msg.hwnd==wnd || IsChild(wnd,msg.hwnd)) && msg.message==WM_KEYDOWN && msg.wParam==VK_F5)
            tracker->reset();
        if(player && msg.hwnd==player->web.window && msg.message==WebPlayer::toggleMessage) {
            player->web.toggle(wnd);
            continue;
        }
        if(player && player->web.window && msg.hwnd==wnd && msg.message==WM_KEYDOWN &&
           msg.wParam==VK_F2 && !(msg.lParam&(1<<30)))
            player->web.toggle(wnd);
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    if(!IsWindow(wnd)) return false;
    if(login && !IsWindow(login->window)) login.reset();
    if(preview.settingsRequested) {
        preview.settingsRequested=false;
        settings.open(wnd);
    }
    auto owner=settings.requested ? settings.window : wnd;
    auto service=settings.requested ? settings.requested : preview.requested;
    settings.requested=preview.requested=nullptr;
    if(service && !player) {
        if(login) SetForegroundWindow(login->window);
        else try {
            login=std::make_unique<WebPlayer>();
            openLogin(*login,owner,*service);
        } catch(...) {
            const bool dismissed=login && login->window && !IsWindow(login->window);
            login.reset();
            if(!IsWindow(wnd)) return false;
            if(dismissed) return true;
            MessageBoxW(wnd,L"ログイン画面を開けませんでした。WebView2 の動作を確認してください。",
                        L"OverlaySync",MB_OK|MB_ICONERROR);
        }
    }
    return IsWindow(wnd)!=FALSE;
}

int wmain(int argc,wchar_t** argv) try {
    if (_isatty(_fileno(stdout))) _setmode(_fileno(stdout),_O_U16TEXT);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr,path,MAX_PATH);
    const auto appDir=fs::path(path).parent_path();
    fs::path patterns=appDir/L"url-patterns.txt";
    std::optional<fs::path> preferences;
    bool probe=false,fixed=false,noPreview=false,exitWithScene=false,settingsOnly=false;
    int contentSeconds=0;
    std::optional<unsigned> playerTimeout;
    std::optional<double> boardWidth;
    Crop crop;
    for(int i=1;i<argc;++i) {
        std::wstring arg=argv[i];
        if(arg==L"--probe") probe=true;
        else if(arg==L"--settings") settingsOnly=true;
        else if(arg==L"--settings-file" && i+1<argc) preferences=fs::absolute(argv[++i]);
        else if(arg==L"--qr-patterns" && i+1<argc) patterns=argv[++i];
        else if(arg==L"--seek-only") continue; // Accepted for existing shortcuts. All sync uses seeks.
        else if(arg==L"--content-seconds" && i+1<argc) {
            const std::wstring value=argv[++i];
            if(value.empty() || value.size()>6 || value.find_first_not_of(L"0123456789")!=value.npos) return 2;
            contentSeconds=std::stoi(value);
            if(!contentSeconds) return 2;
        }
        else if(arg==L"--player-timeout" && i+1<argc) {
            const std::wstring value=argv[++i];
            if(value.empty() || value.size()>6 || value.find_first_not_of(L"0123456789")!=value.npos) return 2;
            playerTimeout=std::stoul(value); // 0 keeps the player open
        }
        else if(arg==L"--fixed-anchor") fixed=true;
        else if(arg==L"--no-preview") noPreview=true;
        else if(arg==L"--exit-with-scene") exitWithScene=true;
        else if(arg==L"--anchor-width" && i+1<argc) boardWidth=std::stod(argv[++i]);
        else return 2;
    }
    if(boardWidth && !(*boardWidth>=0 && *boardWidth<300)) return 2;
    if(settingsOnly && (probe || noPreview)) return 2;
    const auto policy=anchor::UrlPolicy::load(patterns);
    init_apartment(apartment_type::single_threaded);
    SettingsWindow settings(policy,preferences.value_or(probe ? fs::path{} : SettingsWindow::localPath()),
                            playerTimeout.value_or(0));
    Preview preview;
    std::unique_ptr<WebPlayer> login;
    if(settingsOnly) {
        // Standalone sign-in and preferences never enter OpenVR or capture.
        DWORD pid{};
        if(GetConsoleProcessList(&pid,1)==1) FreeConsole();
        settings.open(nullptr);
        while(pumpViewer(preview,settings,login)) WaitMessage();
        return 0;
    }
    SizeInt32 size{960,540};
    auto caption=L"OverlaySync  |  F2  操作画面   |   F3 設定";
    preview.create(caption,!noPreview && !probe ? &policy : nullptr);
    HWND wnd=preview.wnd;
    preview.waitText(L"SteamVR の起動を待っています");
    fitPreview(wnd,size);
    if(!probe && !noPreview) {
        ShowWindow(wnd,SW_SHOWNOACTIVATE);
        if(!IsWindowVisible(wnd)) ShowWindow(wnd,SW_SHOWNOACTIVATE);
    }
    Overlay overlay;
    const auto deadline=GetTickCount64()+12000;
    ULONGLONG nextConnect=0;
    for(;;) {
        if(!pumpViewer(preview,settings,login)) return 0;
        const auto now=GetTickCount64();
        if(now>=nextConnect) {
            if(compositorRunning()) {
                preview.waitText(L"SteamVR に接続しています");
                if(overlay.connect()) break;
            } else {
                if(!nextConnect) std::wcout<<L"Source: waiting for SteamVR startup"<<std::endl;
                preview.waitText(L"SteamVR の起動を待っています");
            }
            if((probe || noPreview) && now>=deadline) {
                std::wcerr<<L"SteamVR is not running"<<std::endl;
                return 7;
            }
            nextConnect=now+1000;
        }
        waitInput(DWORD(nextConnect-now));
    }
    if(!GraphicsCaptureSession::IsSupported()) return 3;
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    com_ptr<IDXGISwapChain> swap;
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width=size.Width; desc.BufferDesc.Height=size.Height;
    desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount=2; desc.OutputWindow=wnd; desc.Windowed=TRUE;
    desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    check_hresult(D3D11CreateDeviceAndSwapChain(overlay.adapter.get(),overlay.adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&desc,swap.put(),
        dev.put(),nullptr,ctx.put()));
    com_ptr<IInspectable> inspect;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.as<IDXGIDevice>().get(),inspect.put()));
    auto device=inspect.as<IDirect3DDevice>();
    constexpr auto fmt=DirectXPixelFormat::B8G8R8A8UIntNormalized;
    std::unique_ptr<Player> player;
    std::string playingUrl;
    ULONGLONG openedAt=0;
    // CLI overrides only affect this run, never the saved preferences.
    auto effective=[&] {
        auto options=settings.values;
        if(playerTimeout) {
            options.closeSeconds=*playerTimeout;
            if(*playerTimeout) options.hideSeconds=std::min(options.hideSeconds,*playerTimeout);
        }
        if(fixed) options.fixedAnchor=1;
        if(exitWithScene) options.exitWithScene=1;
        return options;
    };
    auto options=effective();
    auto width=[&] {return boardWidth.value_or(options.widthCm/100.);};
    anchor::AnchorTracker tracker(dev.get(),overlay.handle,options,width());
    unsigned scenePid=0;
    SizeInt32 output{960,540};
    Probe stats;
    auto start=GetTickCount64(), next=start;
    unsigned frames=0;
    ULONGLONG nextTitle=0,lastQr=start,nextHidden=0;
    bool quit=false,previewShown=true;
    auto closePlayer=[&] {
        overlay.hide();
        player.reset();
        overlay.texture=nullptr;
        crop=Crop{};
        playingUrl.clear();
        fitPreview(wnd,{960,540});
    };
    auto showLoading=[&] {
        preview.waitText(L"QR 認識済み　動画を読み込み中",false);
        overlay.notice(dev.get(),ctx.get(),PlaybackNotice::loading);
    };
    while(IsWindow(wnd) && (!player || IsWindow(player->web.window))) {
        {
            auto system=overlay.system;
            vr::VREvent_t event{};
            while(system->PollNextEvent(&event,sizeof event)) {
                if(event.eventType==vr::VREvent_Quit) {
                    system->AcknowledgeQuit_Exiting();
                    quit=true;
                    break;
                }
            }
            if(quit) break;
        }
        if(!pumpViewer(preview,settings,login,player.get(),&tracker)) break;
        if(auto updated=effective();updated!=options) {
            options=updated;
            tracker.configure(options,width());
        }
        auto now=GetTickCount64();
        bool ready=true;
        {
            auto pid=vr::VRCompositor()->GetCurrentSceneFocusProcess();
            if(scenePid!=pid) {
                if(scenePid && (options.exitWithScene || (probe && player))) break;
                if(player) closePlayer();
                scenePid=pid;
            }
            ready=tracker.tick(ctx.get(),overlay.shown);
            if(!ready) overlay.hide();
            const auto& url=tracker.url();
            if(ready && player && playingUrl!=url) closePlayer();
            if(player && player->web.needsInteraction()) {
                // Stop the capture before revealing the controls. Discard
                // the pool as well as the last texture so no login frame
                // can enter the preview or be replayed on reacquisition.
                if(player->source) {
                    overlay.texture=nullptr;
                    player->close();
                    crop=Crop{};
                }
                player->waitingSince=now;
                player->web.updateInteraction(wnd);
            }
            // Both deadlines start at the last matching QR, including a
            // single corner. The separate login view has no QR lifetime.
            if(ready) lastQr=tracker.lastSeen();
            const bool awaitingInput=player && player->web.needsInteraction();
            if(player && !ready && options.closeDue(now,lastQr) &&
               !(awaitingInput && !player->web.hidden)) {
                std::wcout<<L"Closing idle player missing_ms="<<now-lastQr<<std::endl;
                closePlayer();
            }
            if(player && player->web.qrMuted==ready) {
                if(!player->web.muteForMissingQr(!ready)) {
                    std::wcout<<L"Closing player: WebView audio control unavailable"<<std::endl;
                    closePlayer();
                } else if(ready) preview.waitText(L"");
                else {
                    std::wcout<<L"Player: hidden missing_ms="<<now-lastQr<<std::endl;
                    preview.waitText(L"QR を再検出するまで映像と音声をオフにしています",false);
                }
            }
            if(!player) {
                if(!ready) preview.waitText(tracker.waiting());
                else if(!policy.allows(url)) {
                    overlay.hide();
                    preview.waitText(L"許可リストに一致しない再生URLです（url-patterns.txt）");
                } else if(login) {
                    overlay.notice(dev.get(),ctx.get(),PlaybackNotice::closeLogin);
                    preview.waitText(L"QR を検出しました。ログイン画面を閉じると再生を開始します");
                } else {
                    // WebView creation pumps messages synchronously. Submit
                    // the tracked card before starting the browser.
                    showLoading();
                    UpdateWindow(wnd);
                    std::wstring page(url.begin(),url.end());
                    auto nextPlayer=std::make_unique<Player>();
                    auto& web=nextPlayer->web;
                    web.contentSeconds=contentSeconds;
                    if(page==localTest::page || page==L"https://qr.overlaysync.test/showcase.html")
                        localTest::prepare(web,appDir);
                    std::wcout<<L"Opening QR player"<<std::endl;
                    web.start(page);
                    player=std::move(nextPlayer);
                    playingUrl=url;
                    openedAt=player->waitingSince=GetTickCount64();
                    fitPreview(wnd,output);
                    continue;
                }
            } else {
                player->web.sync(ready?tracker.playback():anchor::PlaybackTarget{});
                if(!overlay.texture) {
                    const auto notice=player->source ? PlaybackNotice::loading :
                        player->web.beforeCapture(now-player->waitingSince);
                    if(notice==PlaybackNotice::none) {
                        player->capture(player->web.window,device);
                        size=player->size;
                    }
                    // Keep the card until the first valid capture actually
                    // replaces it, even if the frame pool is recreated first.
                    if(notice==PlaybackNotice::none || notice==PlaybackNotice::loading) {
                        if(ready) showLoading();
                    } else {
                        preview.waitText(L"サイトでの操作待ちです。F2 で操作画面を表示・非表示にできます",false);
                        if(ready) overlay.notice(dev.get(),ctx.get(),notice);
                    }
                }
            }
            if(now>=nextTitle) {
                std::wstring sync=player && awaitingInput ? L"  サイトでの操作待ち" :
                                  player && player->web.direct ? player->web.syncStatus():L"";
                SetWindowTextW(wnd,(tracker.status()+sync+L"   |   F5 再検出   |   "+caption).c_str());
                nextTitle=now+250;
            }
        }
        if(probe && (player ? now-openedAt>=14500 : now-start>=12000)) break;
        if(!player || !player->source) {
            waitInput(!scenePid ? 250 : tracker.pollDelay());
            continue;
        }
        const bool showPreview=ready && preview.visible();
        if(showPreview && !previewShown && overlay.texture) {
            // Nothing was drawn while hidden, and a paused video has no new frame.
            Texture back;
            check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(back.put())));
            ctx->CopyResource(back.get(),overlay.texture.get());
            check_hresult(swap->Present(0,0));
        }
        previewShown=showPreview;
        // Leaving frames in the pool also stops the capture behind it.
        if(!ready && !probe && tracker.url().empty() && now<nextHidden) {
            waitInput(std::min<DWORD>(30,tracker.pollDelay()));
            continue;
        }
        auto frame=player->pool.TryGetNextFrame();
        if(!frame) {
            // A paused or static player may have no new capture on reacquisition.
            if(ready && !overlay.shown && overlay.texture) overlay.present(ctx.get());
            // The pool holds two frames, so this cannot lose 60 fps video.
            waitInput(tracker.pollDelay());
            continue;
        }
        if(auto latest=player->pool.TryGetNextFrame()) frame=std::move(latest);
        auto s=frame.ContentSize();
        if(s.Width<=0 || s.Height<=0) continue;
        if(s.Width!=size.Width || s.Height!=size.Height) {
            frame.Close();
            size=s;
            player->pool.Recreate(device,fmt,2,size);
            continue;
        }
        RECT r=crop.bounds(player->source,s);
        if(IsRectEmpty(&r)) continue;
        SizeInt32 out{r.right-r.left,r.bottom-r.top};
        if(output.Width!=out.Width || output.Height!=out.Height) {
            overlay.texture=nullptr;
            fitPreview(wnd,out);
            check_hresult(swap->ResizeBuffers(0,out.Width,out.Height,DXGI_FORMAT_UNKNOWN,0));
            output=out;
        }
        nextHidden=now+200;
        Texture src,back;
        auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        check_hresult(access->GetInterface(IID_PPV_ARGS(src.put())));
        D3D11_BOX box{UINT(r.left),UINT(r.top),0,UINT(r.right),UINT(r.bottom),1};
        const bool draw=showPreview || (ready && probe);
        if(draw) {
            check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(back.put())));
            ctx->CopySubresourceRegion(back.get(),0,0,0,0,src.get(),0,&box);
        }
        // Keep the latest frame while hidden. Set the texture before
        // showing the overlay so the last pre-loss frame cannot flash.
        overlay.update(dev.get(),ctx.get(),src.get(),box);
        if(ready) {
            overlay.present(ctx.get());
            if(!preview.waiting.empty()) preview.waitText(L"");
        }
        if(probe && draw && now>=next) {
            stats.measure(dev.get(),ctx.get(),back.get(),out.Width,out.Height);
            next=now+300;
        }
        if(draw) {
            // Desktop refresh must not pace the independent VR tracker.
            auto result=swap->Present(0,DXGI_PRESENT_DO_NOT_WAIT);
            if(result!=DXGI_ERROR_WAS_STILL_DRAWING) check_hresult(result);
        }
        ++frames;
    }
    if(probe && (!tracker.hasLocked() || !player)) {
        std::wcerr<<L"Anchor not acquired\n";
        return 7;
    }
    std::wcout << L"size=" << size.Width << L"x" << size.Height << L" output=" << output.Width << L"x" << output.Height << L" frames=" << frames
        << L" samples=" << stats.samples << L" lit=" << stats.lit << L" changed=" << stats.changed << std::endl;
    return probe && stats.changed<2 ? 4 : 0;
} catch(hresult_error const& e) {
    std::wcerr << std::hex << unsigned(e.code().value) << L" " << e.message().c_str() << std::endl;
    return 1;
} catch(std::exception const& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
