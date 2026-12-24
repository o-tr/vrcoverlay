#include <windows.h>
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

struct Overlay {
    vr::VROverlayHandle_t handle{};
    vr::IVRSystem* system=nullptr;
    com_ptr<IDXGIAdapter> adapter;
    Texture texture;

    void check(vr::EVROverlayError error) {
        if(error) throw std::runtime_error(vr::VROverlay()->GetOverlayErrorNameFromEnum(error));
    }
    bool shown=false;
    void start() {
        vr::EVRInitError error{};
        system=vr::VR_Init(&error,vr::VRApplication_Overlay);
        if(error) throw std::runtime_error(vr::VR_GetVRInitErrorAsEnglishDescription(error));
        int32_t index=-1;
        system->GetDXGIOutputInfo(&index);
        if(index>=0) {
            com_ptr<IDXGIFactory1> dxgi;
            check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(dxgi.put())));
            check_hresult(dxgi->EnumAdapters(index,adapter.put()));
        }
        auto api=vr::VROverlay();
        check(api->CreateOverlay("vrcoverlay.phase0","VRCOverlay",&handle));
        check(api->SetOverlayFlag(handle,vr::VROverlayFlags_IgnoreTextureAlpha,true));
    }
    void visible(bool value) {
        if(value==shown || (value&&!texture)) return;
        auto api=vr::VROverlay();
        check(value?api->ShowOverlay(handle):api->HideOverlay(handle));
        shown=value;
    }
    void update(ID3D11Device* dev,ID3D11DeviceContext* ctx,ID3D11Texture2D* src,const D3D11_BOX& box) {
        if(!texture) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width=box.right-box.left; d.Height=box.bottom-box.top;
            d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
            d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            d.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
            check_hresult(dev->CreateTexture2D(&d,nullptr,texture.put()));
        }
        ctx->CopySubresourceRegion(texture.get(),0,0,0,0,src,0,&box);
    }
    void present(ID3D11DeviceContext* ctx) {
        ctx->Flush();
        vr::Texture_t t{texture.get(),vr::TextureType_DirectX,vr::ColorSpace_Gamma};
        check(vr::VROverlay()->SetOverlayTexture(handle,&t));
        visible(true);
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

// Use the public scene PID only to locate the app's own desktop view.
// This is a different source from the compositor's per-eye mirrors.
struct SceneView {
    vr::IVRSystem* runtime{};
    DWORD pid{};
    HWND target{};
    long long area{};
    HWND findWindow(DWORD process) {
        pid=process;
        target=nullptr;
        area=0;
        EnumWindows([](HWND h,LPARAM data)->BOOL {
            auto& view=*reinterpret_cast<SceneView*>(data);
            DWORD owner=0;
            GetWindowThreadProcessId(h,&owner);
            if(owner!=view.pid || !IsWindowVisible(h) || IsIconic(h) || GetWindow(h,GW_OWNER)) return TRUE;
            RECT r{};
            GetClientRect(h,&r);
            auto size=1LL*r.right*r.bottom;
            if(size>view.area) {view.area=size;view.target=h;}
            return TRUE;
        },LPARAM(this));
        return target;
    }
    HWND find() {
        vr::EVRInitError err{};
        runtime=vr::VR_Init(&err,vr::VRApplication_Background);
        if(!runtime) throw std::runtime_error(vr::VR_GetVRInitErrorAsEnglishDescription(err));
        if(!vr::VRCompositor()) throw std::runtime_error("SteamVR compositor unavailable");
        pid=vr::VRCompositor()->GetCurrentSceneFocusProcess();
        if(!pid) throw std::runtime_error("Start a VR application before --scene-view");
        findWindow(pid);
        if(!target) throw std::runtime_error("No visible scene window. Restore the desktop view.");
        std::wcout<<L"Scene desktop PID="<<pid<<std::endl;
        return target;
    }
    ~SceneView(){if(runtime) vr::VR_Shutdown();}
};

struct DesktopCheck {
    int samples{},tags{},primary{};
    void check(ID3D11Device* dev,ID3D11DeviceContext* ctx,ID3D11Texture2D* target) {
        D3D11_TEXTURE2D_DESC d{};
        target->GetDesc(&d);
        d.Usage=D3D11_USAGE_STAGING;
        d.BindFlags=d.MiscFlags=0;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        Texture staging;
        check_hresult(dev->CreateTexture2D(&d,nullptr,staging.put()));
        ctx->CopyResource(staging.get(),target);
        std::vector<uint8_t> lum(size_t(d.Width)*d.Height);
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&m));
        unsigned vivid=0;
        for(UINT y=0;y<d.Height;++y) {
            auto row=static_cast<const BYTE*>(m.pData)+y*m.RowPitch;
            for(UINT x=0;x<d.Width;++x) {
                auto p=row+x*4;
                lum[y*d.Width+x]=uint8_t((p[0]+p[1]*2+p[2])/4);
                if(std::max({p[0],p[1],p[2]})>180 && std::min({p[0],p[1],p[2]})<40) ++vivid;
            }
        }
        ctx->Unmap(staging.get(),0);
        auto found=anchor::decode(lum.data(),d.Width,d.Height,d.Width);
        tags=std::max(tags,int(found.size()));
        if(vivid>d.Width*d.Height/30) ++primary;
        ++samples;
    }
};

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
    ~Player(){close();}
};

// The clean desktop image never becomes the player's texture. It is only
// sampled on demand, after seeing a QR in the active OpenVR scene.
struct CleanView {
    using SceneFrame=anchor::AnchorTracker::SceneFrame;
    WindowCapture capture;
    Crop crop;
    Texture copy;
    int columns=1;
    DWORD pid{};
    ULONGLONG retry{};
    void reset() {
        capture.close();
        copy=nullptr;
        crop=Crop{};
        retry=0;
    }
    SceneFrame read(DWORD current,ID3D11Device* dev,ID3D11DeviceContext* ctx,
                    const IDirect3DDevice& device) try {
        if(current!=pid) {reset();pid=current;}
        if(!current || GetTickCount64()<retry) return {};
        DWORD owner=0;
        if(capture.source) GetWindowThreadProcessId(capture.source,&owner);
        if(owner!=current || !IsWindowVisible(capture.source) || IsIconic(capture.source)) {
            reset();
            SceneView view;
            auto hwnd=view.findWindow(current);
            if(!hwnd) {retry=GetTickCount64()+700;return {};}
            capture.capture(hwnd,device);
        }
        auto frame=capture.pool.TryGetNextFrame();
        if(!frame) return {};
        if(auto latest=capture.pool.TryGetNextFrame()) frame=std::move(latest);
        // WGC stamps each frame in 100 ns units on the performance-counter
        // timeline. Subtract the time queued before our next QR read.
        LARGE_INTEGER counter{},frequency{};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&counter);
        const auto captured=frame.SystemRelativeTime().count();
        const double age=1000.*counter.QuadPart/frequency.QuadPart-captured/10000.;
        const auto ageMs=captured>0 && age>0 ? ULONGLONG(std::llround(age)) : 0;
        auto s=frame.ContentSize();
        if(s.Width<=0 || s.Height<=0) return {};
        if(s.Width!=capture.size.Width || s.Height!=capture.size.Height) {
            frame.Close();
            capture.size=s;
            capture.pool.Recreate(device,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,s);
            return {};
        }
        auto r=crop.bounds(capture.source,s);
        r.right=r.left+(r.right-r.left)/columns;
        if(IsRectEmpty(&r)) return {};
        Texture src;
        auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        check_hresult(access->GetInterface(IID_PPV_ARGS(src.put())));
        auto width=UINT(r.right-r.left),height=UINT(r.bottom-r.top);
        D3D11_TEXTURE2D_DESC d{};
        if(copy) copy->GetDesc(&d);
        if(!copy || d.Width!=width || d.Height!=height) {
            copy=nullptr;
            d.Width=width;d.Height=height;
            d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
            d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            check_hresult(dev->CreateTexture2D(&d,nullptr,copy.put()));
            std::wcout<<L"Scene view "<<width<<L"x"<<height<<L" of "<<s.Width<<L"x"<<s.Height<<std::endl;
        }
        D3D11_BOX box{UINT(r.left),UINT(r.top),0,UINT(r.right),UINT(r.bottom),1};
        ctx->CopySubresourceRegion(copy.get(),0,0,0,0,src.get(),0,&box);
        return {copy.get(),ageMs};
    } catch(const hresult_error&) {
        reset();
        retry=GetTickCount64()+1000;
        std::wcout<<L"Scene desktop capture unavailable"<<std::endl;
        return {};
    }
};

// Sleep until the next poll, but handle window messages immediately.
void waitInput(DWORD ms) {
    MsgWaitForMultipleObjectsEx(0,nullptr,ms,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
}

// Share the playback profile, but never capture a login window or install
// the playback scripts in it. Only a preview button can start this view.
void openLogin(WebPlayer& web,HWND owner,const LoginService& service) {
    WNDCLASSW wc{};
    wc.lpfnWndProc=DefWindowProcW;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=L"VRCOverlayLogin";
    wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));
    if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) throw_last_error();
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if(!GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&monitor)) throw_last_error();
    auto& r=monitor.rcWork;
    const auto w=std::min(1160L,r.right-r.left),h=std::min(840L,r.bottom-r.top);
    const auto title=std::wstring(service.label)+L" にログイン  |  F2 または × で戻る";
    web.window=CreateWindowExW(0,wc.lpszClassName,title.c_str(),WS_CAPTION|WS_SYSMENU,
        (r.left+r.right-w)/2,(r.top+r.bottom-h)/2,w,h,owner,nullptr,wc.hInstance,nullptr);
    if(!web.window) throw_last_error();
    web.initialize(WebPlayer::profilePath(false));
    web.restrictNavigation([service,host=web.window,title](std::wstring_view uri) {
        if(!service.permits(uri)) {
            SetWindowTextW(host,L"この移動先には対応していません  |  F2 または × で戻る");
            return false;
        }
        auto origin=uri.substr(0,uri.find(L'/',8));
        SetWindowTextW(host,(title+L"  |  "+std::wstring(origin)).c_str());
        return true;
    });
    check_hresult(web.view->Navigate(service.page));
    ShowWindow(web.window,SW_SHOW);
    SetForegroundWindow(web.window);
    check_hresult(web.controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC));
}

int wmain(int argc,wchar_t** argv) try {
    if (_isatty(_fileno(stdout))) _setmode(_fileno(stdout),_O_U16TEXT);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr,path,MAX_PATH);
    const auto appDir=fs::path(path).parent_path();
    fs::path patterns=appDir/L"url-patterns.txt";
    bool seekOnly=false,probe=false,sceneView=false,fixed=false,noPreview=false,exitWithScene=false;
    int contentSeconds=0,columns=1;
    ULONGLONG playerTimeout=300;
    double boardWidth=0;
    Crop crop;
    for(int i=1;i<argc;++i) {
        std::wstring arg=argv[i];
        if(arg==L"--probe") probe=true;
        else if(arg==L"--scene-view") sceneView=true;
        else if(arg==L"--qr-patterns" && i+1<argc) patterns=argv[++i];
        else if(arg==L"--seek-only") seekOnly=true;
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
        else if(arg==L"--scene-columns" && i+1<argc) columns=std::stoi(argv[++i]);
        else if(arg==L"--no-preview") noPreview=true;
        else if(arg==L"--exit-with-scene") exitWithScene=true;
        else if(arg==L"--anchor-width" && i+1<argc) boardWidth=std::stod(argv[++i]);
        else return 2;
    }
    if(!(boardWidth>=0 && boardWidth<300) || columns<1 || columns>3 || (sceneView && !probe)) return 2;
    const bool anchored=!sceneView;
    const auto policy=anchor::UrlPolicy::load(patterns);
    init_apartment(sceneView ? apartment_type::multi_threaded : apartment_type::single_threaded);
    SceneView desktop;
    if(!GraphicsCaptureSession::IsSupported()) return 3;
    SizeInt32 size{960,540};
    auto caption=sceneView ? L"VRCOverlay | Scene desktop" :
        L"VRCOverlay  |  F2  操作画面";
    Preview preview;
    preview.create(caption,anchored && !noPreview && !probe ? &policy : nullptr);
    HWND wnd=preview.wnd;
    if(anchored) preview.waitText(L"QR アンカーを探しています");
    Overlay overlay;
    if(anchored) overlay.start();
    fitPreview(wnd,size);
    if(!probe && !noPreview) {
        ShowWindow(wnd,SW_SHOWNOACTIVATE);
        if(!IsWindowVisible(wnd)) ShowWindow(wnd,SW_SHOWNOACTIVATE);
    }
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
    std::unique_ptr<WebPlayer> login;
    std::string playingUrl;
    ULONGLONG openedAt=0;
    std::unique_ptr<anchor::AnchorTracker> tracker;
    if(anchored) tracker=std::make_unique<anchor::AnchorTracker>(dev.get(),overlay.handle,boardWidth);
    else {
        player=std::make_unique<Player>();
        player->capture(desktop.find(),device);
        size=player->size;
    }
    CleanView clean;
    clean.columns=columns;
    anchor::AnchorTracker::SceneReader scene;
    if(anchored && !fixed) scene=[&](unsigned pid){
        return clean.read(pid,dev.get(),ctx.get(),device);
    };
    unsigned scenePid=0;
    SizeInt32 output{960,540};
    Probe stats;
    DesktopCheck desktopStats;
    auto start=GetTickCount64(), next=start;
    unsigned frames=0;
    ULONGLONG nextTitle=0,lastReady=start,nextHidden=0;
    bool quit=false,previewShown=true;
    auto closePlayer=[&] {
        overlay.visible(false);
        player.reset();
        overlay.texture=nullptr;
        crop=Crop{};
        playingUrl.clear();
        fitPreview(wnd,{960,540});
    };
    while(IsWindow(wnd) && (!player || IsWindow(player->source))) {
        {
            auto system=sceneView?desktop.runtime:overlay.system;
            vr::VREvent_t event{};
            while(system->PollNextEvent(&event,sizeof event)) {
                if(event.eventType==vr::VREvent_Quit) {
                    system->AcknowledgeQuit_Exiting();
                    quit=true;
                    break;
                }
            }
            if(quit) break;
            if(sceneView && vr::VRCompositor()->GetCurrentSceneFocusProcess()!=desktop.pid) break;
        }
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(preview.key(msg)) continue;
            if(login && ((msg.hwnd==login->window && msg.message==WebPlayer::toggleMessage) ||
                         (msg.message==WM_KEYDOWN && msg.wParam==VK_F2 && msg.hwnd==login->window))) {
                login.reset();
                SetForegroundWindow(wnd);
                continue;
            }
            if(tracker && (msg.hwnd==wnd || IsChild(wnd,msg.hwnd)) && msg.message==WM_KEYDOWN && msg.wParam==VK_F5) {
                tracker->reset();
                clean.reset();
            }
            if(player && player->web.window && msg.hwnd==player->source && msg.message==WebPlayer::toggleMessage) {
                player->web.toggle(wnd);
                continue;
            }
            if(player && player->web.window && msg.hwnd==wnd && msg.message==WM_KEYDOWN &&
               msg.wParam==VK_F2 && !(msg.lParam&(1<<30)))
                player->web.toggle(wnd);
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if(!IsWindow(wnd)) break;
        if(login && !IsWindow(login->window)) login.reset();
        if(auto service=preview.requested; service && !player) {
            preview.requested=nullptr;
            if(login) SetForegroundWindow(login->window);
            else try {
                login=std::make_unique<WebPlayer>();
                openLogin(*login,wnd,*service);
            } catch(...) {
                login.reset();
                if(!IsWindow(wnd)) break;
                MessageBoxW(wnd,L"ログイン画面を開けませんでした。WebView2 の動作を確認してください。",
                            L"VRCOverlay",MB_OK|MB_ICONERROR);
            }
        }
        auto now=GetTickCount64();
        bool ready=true;
        if(tracker) {
            auto pid=vr::VRCompositor()->GetCurrentSceneFocusProcess();
            if(scenePid!=pid) {
                if(scenePid && (exitWithScene || (probe && player))) break;
                if(player) closePlayer();
                clean.reset();
                scenePid=pid;
            }
            ready=tracker->tick(ctx.get(),overlay.shown,scene);
            const auto& url=tracker->url();
            if(ready && player && playingUrl!=url) closePlayer();
            // A finished movie or a viewer who left would otherwise keep a
            // browser decoding video for the rest of the session. Never
            // close it while its window is in use, for example for a login.
            if(ready || (player && !player->web.hidden)) lastReady=now;
            if(player && playerTimeout && now>lastReady+playerTimeout*1000) {
                std::wcout<<L"Closing idle player"<<std::endl;
                closePlayer();
            }
            // The desktop view is only needed once a board has been seen.
            if(tracker->idle() && clean.capture.source) clean.reset();
            if(!player) {
                if(!ready) preview.waitText(L"QR アンカーを探しています");
                else if(!policy.allows(url)) preview.waitText(L"許可リストに一致しない再生URLです（url-patterns.txt）");
                else if(login) preview.waitText(L"QR を検出しました。ログイン画面を閉じると再生を開始します");
                else {
                    std::wstring page(url.begin(),url.end());
                    auto nextPlayer=std::make_unique<Player>();
                    auto& web=nextPlayer->web;
                    web.seekOnly=seekOnly;
                    web.contentSeconds=contentSeconds;
                    if(page==localTest::page || page==L"https://qr.vrcoverlay.test/showcase.html")
                        localTest::prepare(web,appDir);
                    std::wcout<<L"Opening QR player"<<std::endl;
                    nextPlayer->capture(web.start(page),device);
                    player=std::move(nextPlayer);
                    size=player->size;
                    playingUrl=url;
                    openedAt=lastReady=GetTickCount64();
                    preview.waitText(L"");
                    fitPreview(wnd,output);
                    continue;
                }
            }
            if(!ready || !player) overlay.visible(false);
            if(player) player->web.sync(ready?tracker->playback():anchor::PlaybackTarget{});
            if(now>=nextTitle) {
                std::wstring sync=player && player->web.direct ? player->web.syncStatus():L"";
                SetWindowTextW(wnd,(tracker->status()+sync+L"   |   F5 再検出   |   "+caption).c_str());
                nextTitle=now+250;
            }
        }
        if(probe && (sceneView ? now-start>=6000 : (player ? now-openedAt>=14500 : now-start>=12000))) break;
        if(!player) {
            waitInput(!scenePid ? 250 : tracker->idle() ? 100 : 16);
            continue;
        }
        const bool showPreview=preview.visible();
        if(showPreview && !previewShown && overlay.texture) {
            // Nothing was drawn while hidden, and a paused video has no new frame.
            Texture back;
            check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(back.put())));
            ctx->CopyResource(back.get(),overlay.texture.get());
            check_hresult(swap->Present(0,0));
        }
        previewShown=showPreview;
        // Leaving frames in the pool also stops the capture behind it.
        if(anchored && !ready && !probe && now<nextHidden) { waitInput(30);continue; }
        auto frame=player->pool.TryGetNextFrame();
        if(!frame) {
            // A paused or static player may have no new capture on reacquisition.
            if(anchored && ready && !overlay.shown && overlay.texture) overlay.present(ctx.get());
            // The pool holds two frames, so this cannot lose 60 fps video.
            waitInput(10);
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
        if(sceneView) r.right=r.left+(r.right-r.left)/columns;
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
        const bool draw=showPreview || probe;
        if(draw) {
            check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(back.put())));
            ctx->CopySubresourceRegion(back.get(),0,0,0,0,src.get(),0,&box);
        }
        if(anchored) {
            // Keep the latest frame while hidden. Set the texture before
            // showing the overlay so the last pre-loss frame cannot flash.
            overlay.update(dev.get(),ctx.get(),src.get(),box);
            if(ready) overlay.present(ctx.get());
        }
        if(probe && now>=next) {
            stats.measure(dev.get(),ctx.get(),back.get(),out.Width,out.Height);
            if(sceneView) desktopStats.check(dev.get(),ctx.get(),back.get());
            next=now+300;
        }
        if(draw) check_hresult(swap->Present(1,0));
        ++frames;
    }
    if(probe && tracker && (!tracker->hasLocked() || !player)) {
        std::wcerr<<L"Anchor not acquired\n";
        return 7;
    }
    std::wcout << L"size=" << size.Width << L"x" << size.Height << L" output=" << output.Width << L"x" << output.Height << L" frames=" << frames
        << L" samples=" << stats.samples << L" lit=" << stats.lit << L" changed=" << stats.changed << std::endl;
    if(probe && sceneView) {
        std::wcout<<L"Desktop samples="<<desktopStats.samples
            <<L" tags="<<desktopStats.tags<<L" vivid="<<desktopStats.primary<<std::endl;
        return desktopStats.samples?0:4;
    }
    return probe && stats.changed<2 ? 4 : 0;
} catch(hresult_error const& e) {
    std::wcerr << std::hex << unsigned(e.code().value) << L" " << e.message().c_str() << std::endl;
    return 1;
} catch(std::exception const& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
