#include "vr-image.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <cstdio>
#include <vector>

using namespace anchor;
namespace {
// A real OpenVR scene client. Only the rendered image crosses into the tracking app.
struct Runtime {
    vr::IVRSystem* sys{};
    Runtime() {
        vr::EVRInitError e{};
        sys=vr::VR_Init(&e,vr::VRApplication_Scene);
        if(!sys) throw std::runtime_error(vr::VR_GetVRInitErrorAsEnglishDescription(e));
        if(!vr::VRCompositor()) throw std::runtime_error("Compositor unavailable");
        vr::VRCompositor()->SetTrackingSpace(vr::TrackingUniverseStanding);
    }
    ~Runtime(){vr::VR_Shutdown();}
};

constexpr int tile=1024;
constexpr int panel=512;
struct alignas(16) Parameters {
    float position[4],right[4],up[4],normal[4],projection[4],options[4];
};
void copy(float* dst,V3 p){dst[0]=float(p.x); dst[1]=float(p.y); dst[2]=float(p.z);}
constexpr char planeShader[]=R"(
Texture2D board:register(t0);
SamplerState linearSampler:register(s0);
cbuffer scene:register(b0) {
    float4 p,axisX,axisY,axisZ,frustum,options;
};
float4 ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
    float3 ray=float3(lerp(frustum.x,frustum.y,uv.x),-lerp(frustum.z,frustum.w,uv.y),-1);
    float k=dot(p.xyz,axisZ.xyz)/dot(ray,axisZ.xyz);
    float3 q=ray*k-p.xyz;
    float2 st=float2(dot(q,axisX.xyz),-dot(q,axisY.xyz)*16/9)/options.x+0.5;
    if(k>0 && all(st>=0) && all(st<=1) && options.y<1) {
        if(options.z>1 && (st.x>0.5 || st.y>0.5)) return float4(0.04,0.06,0.09,1);
        if(options.z>0 && st.x>0.8 && st.y<0.38) return float4(0.04,0.06,0.09,1);
        return float4(board.SampleLevel(linearSampler,st,0).rgb,1);
    }
    float2 grid=abs(frac((uv-0.5)*20+0.5)-0.5);
    float gridLine=1-smoothstep(0.0,0.024,min(grid.x,grid.y));
    float3 base=lerp(float3(0.04,0.07,0.12),float3(0.11,0.19,0.24),saturate(uv.y));
    return float4(base+gridLine*0.035,1);
})";
constexpr char copyShader[]=R"(
Texture2D img:register(t0); SamplerState samp:register(s0);
float4 ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
    return float4(img.Sample(samp,uv).rgb,1);
})";

struct Experiment {
    Runtime runtime;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11Buffer> parameters;
    Surface submitted[2],post[2],boardTexture;
    Mirrors mirrors;
    Quad plane,blit,mirrorBlit;
    HWND window{};
    bool silent{},hidden{},showcase{},holdTest{},blankDesktop{};
    std::string url="https://qr.vrcoverlay.test/index.html";
    int second=-1,occluded=0;
    double x=0.22,y=0.10,z=-2.0,yaw=0.16,pitch=-0.05,boardWidth=2.60;
    Transform home{};
    bool first=true;
    Pose relative{};
    Stereo optics{};
    void init() {
        auto sys=runtime.sys;
        char model[256]{};
        sys->GetStringTrackedDeviceProperty(0,vr::Prop_ModelNumber_String,model,sizeof model);
        
        if(silent && std::string(model)!="Null Model Number")
            throw std::runtime_error("Automatic test requires Null Driver");
        int32_t index=-1;
        sys->GetDXGIOutputInfo(&index);
        ComPtr<IDXGIFactory1> factory;
        checked(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter> adapter;
        if(index>=0) checked(factory->EnumAdapters(index,&adapter));
        checked(D3D11CreateDevice(adapter.Get(),adapter?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_HARDWARE,
            nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx));
        {
            int width=std::min(silent?tile:3*panel,GetSystemMetrics(SM_CXSCREEN)-40);
            if(!silent) width-=width%3;
            RECT r{0,0,width,silent?width:width/3};
            DWORD style=WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
            AdjustWindowRect(&r,style,FALSE);
            window=CreateWindowExW(0,L"STATIC",
                silent ? L"Anchor scene   |   Left eye, before SteamVR" :
                L"VRCOverlay    |    1   Scene (left)      2   SteamVR (left)      3   SteamVR (right)    |    Arrows: move    Q/E: tilt    W/S: depth    H: hide    C: 4/3/1 QR    Esc: close",
                style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            if(!window) throw std::runtime_error("Preview window failed");
            DXGI_SWAP_CHAIN_DESC d{};
            d.BufferDesc.Width=silent?tile:panel*3; d.BufferDesc.Height=silent?tile:panel;
            d.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            d.BufferCount=2;
            d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
            d.SampleDesc.Count=1; d.Windowed=TRUE; d.OutputWindow=window;
            d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
            checked(factory->CreateSwapChain(dev.Get(),&d,&swap));
            ComPtr<ID3D11Texture2D> back;
            checked(swap->GetBuffer(0,IID_PPV_ARGS(&back)));
            checked(dev->CreateRenderTargetView(back.Get(),nullptr,&target));
            ShowWindow(window,silent?SW_SHOWNOACTIVATE:SW_SHOW);
            if(!IsWindowVisible(window)) ShowWindow(window,silent?SW_SHOWNOACTIVATE:SW_SHOW);
            GetClientRect(window,&r);
            std::cout<<"Scene window visible="<<IsWindowVisible(window)<<" client="<<r.right<<"x"<<r.bottom<<std::endl;
        }
        for(int e=0;e<2;++e) {
            submitted[e].init(dev.Get(),1536,1536,DXGI_FORMAT_R8G8B8A8_UNORM,silent);
            post[e].init(dev.Get(),tile,tile,DXGI_FORMAT_R8G8B8A8_UNORM,true);
            optics[e]=camera(e,tile,tile);
        }
        boardTexture.init(dev.Get(),W,H,DXGI_FORMAT_B8G8R8A8_UNORM);
        plane.init(dev.Get(),planeShader);
        blit.init(dev.Get(),copyShader);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth=sizeof(Parameters); bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        checked(dev->CreateBuffer(&bd,nullptr,&parameters));
        std::cout<<"HMD="<<model<<std::endl;
    }

    bool events() {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.message==WM_KEYDOWN) {
                switch(msg.wParam) {
                case VK_ESCAPE:return false;
                case VK_LEFT: x-=0.05;break;
                case VK_RIGHT:x+=0.05;break;
                case VK_UP:y+=0.05;break;
                case VK_DOWN:y-=0.05;break;
                case 'Q':yaw-=0.04;break;
                case 'E':yaw+=0.04;break;
                case 'W':z=std::min(-0.5,z+0.1);break;
                case 'S':z-=0.1;break;
                case 'C':occluded=(occluded+1)%3;break;
                case 'H':hidden=!hidden;break;
                }
            }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        vr::VREvent_t event{};
        while(runtime.sys->PollNextEvent(&event,sizeof event)) {
            if(event.eventType==vr::VREvent_Quit) {
                runtime.sys->AcknowledgeQuit_Exiting();
                return false;
            }
        }
        return IsWindow(window)!=FALSE;
    }

    void render(int time) {
        if(time!=second) {
            second=time;
            auto image=board(time,url);
            ctx->UpdateSubresource(boardTexture.tex.Get(),0,nullptr,image.data(),W*4,0);
        }
        vr::TrackedDevicePose_t head{};
        auto c=vr::VRCompositor();
        if(c->WaitGetPoses(&head,1,nullptr,0) || !head.bPoseIsValid)
            throw std::runtime_error("HMD pose unavailable");
        auto h=Transform::from(head.mDeviceToAbsoluteTracking);
        if(first) {home=h;first=false;}
        V3 right{cos(yaw),0,-sin(yaw)};
        V3 up{sin(pitch)*sin(yaw),cos(pitch),sin(pitch)*cos(yaw)};
        auto m=home*Transform{{x,y,z},right,up,cross(right,up)};
        relative={{h.unrotate(m.o-h.o),h.unrotate(m.x),h.unrotate(m.y),h.unrotate(m.z)},boardWidth};
        for(int e=0;e<2;++e) {
            auto& a=optics[e];
            auto& eye=a.eye;
            Parameters u{};
            copy(u.position,eye.unrotate(relative.plane.o-eye.o));
            copy(u.right,eye.unrotate(relative.plane.x));
            copy(u.up,eye.unrotate(relative.plane.y));
            copy(u.normal,eye.unrotate(relative.plane.z));
            u.projection[0]=float(a.left); u.projection[1]=float(a.right);
            u.projection[2]=float(a.top); u.projection[3]=float(a.bottom);
            u.options[0]=float(boardWidth); u.options[1]=float(hidden); u.options[2]=float(occluded);
            ctx->UpdateSubresource(parameters.Get(),0,nullptr,&u,0,0);
            ctx->PSSetConstantBuffers(0,1,parameters.GetAddressOf());
            plane.draw(ctx.Get(),submitted[e].rtv.Get(),boardTexture.srv.Get(),1536,1536);
            vr::Texture_t texture{submitted[e].tex.Get(),vr::TextureType_DirectX,vr::ColorSpace_Gamma};
            auto error=c->Submit(vr::EVREye(e),&texture);
            if(error) throw std::runtime_error("Scene submit failed: "+std::to_string(error));
        }
        ctx->Flush();
        if(!mirrors.eyes[0].srv) {
            mirrors.acquire(dev.Get());
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            mirrors.eyes[0].srv->GetDesc(&d);
            const bool srgb=d.Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || d.Format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            std::cout<<"Mirror SRV format="<<d.Format<<" sRGB="<<srgb<<std::endl;
            mirrorBlit.init(dev.Get(),srgb ? R"(
                Texture2D img:register(t0); SamplerState samp:register(s0);
                float4 ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
                    float3 c=img.Sample(samp,uv).rgb;
                    return float4(lerp(12.92*c,1.055*pow(abs(c),1.0/2.4)-0.055,step(0.0031308,c)),1);
                })" : copyShader);
        }
        if(blankDesktop) {
            const float blank[4]={.05f,.05f,.05f,1};
            ctx->ClearRenderTargetView(target.Get(),blank);
        } else if(silent) {
            blit.draw(ctx.Get(),target.Get(),submitted[0].srv.Get(),tile,tile);
        } else {
            blit.draw(ctx.Get(),target.Get(),submitted[0].srv.Get(),panel,panel);
            for(int i=0;i<2;++i)
                mirrorBlit.draw(ctx.Get(),target.Get(),mirrors.eyes[i].srv,panel,panel,(i+1)*panel);
        }
        checked(swap->Present(0,0));
    }
    ~Experiment(){if(window && IsWindow(window)) DestroyWindow(window);}

    std::vector<uint32_t> snapshot(Surface& surface,int size) {
        ctx->CopyResource(surface.stage.Get(),surface.tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        std::vector<uint32_t> result(size*size);
        checked(ctx->Map(surface.stage.Get(),0,D3D11_MAP_READ,0,&map));
        for(int row=0;row<size;++row) {
            auto src=static_cast<const BYTE*>(map.pData)+row*map.RowPitch;
            for(int col=0;col<size;++col) {
                auto p=src+4*col;
                result[row*size+col]=0xff000000u|(p[0]<<16)|(p[1]<<8)|p[2];
            }
        }
        ctx->Unmap(surface.stage.Get(),0);
        return result;
    }
};

struct Score {
    double overlap{};
    int area{};
    char color{};
};

// Test-only, restricted to the synthetic Null HMD scene. Read back two
// identically cropped views of this app's submitted left eye and its mirror.
struct Comparison {
    Surface surface;
    std::ofstream stream;
    int frames=0;
    void open(Experiment& app,const std::wstring& path) {
        if(!app.silent || !app.showcase) throw std::runtime_error("Use --showcase with --record");
        stream.open(std::filesystem::path(path),std::ios::binary);
        if(!stream) throw std::runtime_error("Cannot open comparison file");
        surface.init(app.dev.Get(),1536,768,DXGI_FORMAT_R8G8B8A8_UNORM,true);
    }
    void update(Experiment& app,ULONGLONG elapsed) {
        if(!stream.is_open() || elapsed<650 || frames>=240 ||
                (elapsed-650)*24<ULONGLONG(frames)*1000) return;
        auto ctx=app.ctx.Get();
        app.blit.draw(ctx,surface.rtv.Get(),app.submitted[0].srv.Get(),768,768);
        app.mirrorBlit.draw(ctx,surface.rtv.Get(),app.mirrors.eyes[0].srv,768,768,768);
        ctx->CopyResource(surface.stage.Get(),surface.tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        checked(ctx->Map(surface.stage.Get(),0,D3D11_MAP_READ,0,&map));
        for(int row=184;row<584;++row) {
            auto src=static_cast<const char*>(map.pData)+row*map.RowPitch+64*4;
            stream.write(src,640*4);
            stream.write(src+768*4,640*4);
        }
        ctx->Unmap(surface.stage.Get(),0);
        if(!stream) throw std::runtime_error("Could not write comparison frame");
        ++frames;
    }
};
char primary(uint32_t pixel) {
    int r=(pixel>>16)&255,g=(pixel>>8)&255,b=pixel&255;
    if(r>160 && g<64 && b<64) return 'R';
    if(g>160 && r<64 && b<64) return 'G';
    if(b>160 && r<64 && g<64) return 'B';
    return 0;
}

// The verifier has the ground truth, but the overlay does not. Measure overlap
// in image space across the complete projected quad, not just its centre.
Score score(const Camera& cam,const Pose& target,const std::vector<uint32_t>& image) {
    int intersection=0,count=0,expected=0;
    for(int y=0;y<tile;++y) for(int x=0;x<tile;++x) {
        auto uv=cam.slope({x+0.5,y+0.5});
        V3 ray=cam.eye.rotate({uv.x,uv.y,-1});
        V3 o=cam.eye.o-target.plane.o;
        V3 pt=o-ray*(dot(o,target.plane.z)/dot(ray,target.plane.z));
        bool inside=std::abs(dot(pt,target.plane.x))<target.width*0.5 &&
                    std::abs(dot(pt,target.plane.y))<target.width*H/(2*W);
        bool rgb=primary(image[y*tile+x])!=0;
        intersection+=inside&&rgb;
        expected+=inside;
        count+=rgb;
    }
    auto center=cam.project(target.plane.o);
    return {double(intersection)/std::max(1,count+expected-intersection),count,
            primary(image.at(size_t(center.y)*tile+size_t(center.x)))};
}

struct Validation {
    std::wstring output;
    ULONGLONG firstLock{},sampleAt{};
    int good[6]{};
    double best[6]{};
    ULONGLONG movedAt=0,trackedAfter=0;
    std::string colors;
    int phase=0;
    bool saved=false,savedMask=false;
    Surface centers;
    ULONGLONG lastColorAt=0,nextColorAt=0;
    char lastColor=0;
    // The local URL test movie changes R -> G -> B each second. Read the
    // two composited eye centers together. This sees browser, capture and
    // compositor latency, independently of the player's currentTime value.
    void sampleColor(Experiment& app) {
        const auto now=GetTickCount64();
        if(app.url.empty() || !firstLock || now<nextColorAt) return;
        nextColorAt=now+25;
        if(app.hidden) {lastColor=0;return;}
        if(!centers.tex) centers.init(app.dev.Get(),2,1,DXGI_FORMAT_R8G8B8A8_UNORM,true);
        auto ctx=app.ctx.Get();
        for(int e=0;e<2;++e)
            app.mirrorBlit.draw(ctx,centers.rtv.Get(),app.mirrors.eyes[e].srv,1,1,e);
        ctx->CopyResource(centers.stage.Get(),centers.tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        checked(ctx->Map(centers.stage.Get(),0,D3D11_MAP_READ,0,&map));
        auto pixel=static_cast<const BYTE*>(map.pData);
        auto color=[](const BYTE* p) { return primary((p[0]<<16)|(p[1]<<8)|p[2]); };
        const auto left=color(pixel),right=color(pixel+4);
        ctx->Unmap(centers.stage.Get(),0);
        if(!left || left!=right) return;
        if(lastColor && left!=lastColor && now-lastColorAt<=120)
            std::cout<<"Stereo tick "<<lastColor<<left<<" lo_ms="<<lastColorAt<<" hi_ms="<<now<<std::endl;
        lastColor=left;
        lastColorAt=now;
    }
    void update(Experiment& app,ULONGLONG now) {
        if(!firstLock) return;
        auto elapsed=now-firstLock;
        if(app.holdTest) {
            // The HMD sees a board, but the desktop originally shows nothing.
            // Restore first one and then all markers, then lose them again.
            // Leave room for the 2 s media check, seek and 1 s settling
            // interval before taking independent samples of the first leg.
            if(elapsed>=4750 && phase==0) {app.blankDesktop=false;app.occluded=2;phase=1;}
            if(elapsed>=7250 && phase==1) {app.occluded=0;phase=2;}
            if(elapsed>=9600 && phase==2) {app.blankDesktop=true;phase=3;}
            return;
        }
        if(elapsed>=2800 && phase==0) {
            app.x=-0.32;app.y=-0.14;app.yaw=-0.22;app.pitch=0.08;app.z=-2.25;
            movedAt=now;
            phase=1;
        }
        if(elapsed>=4700 && phase==1) {app.occluded=1;phase=2;}
        if(elapsed>=6100 && phase==2) {app.occluded=2;phase=3;}
        if(elapsed>=7800 && phase==3) {app.occluded=0;app.hidden=true;phase=4;}
        if(elapsed>=9800 && phase==4) {
            app.hidden=false;app.x=0.02;app.y=0;app.yaw=0;app.pitch=0;app.z=-2.30;
            phase=5;
        }
    }

    void measure(Experiment& app,ULONGLONG now) {
        sampleColor(app);
        if(now<sampleAt) return;
        sampleAt=now+((phase==1 && !trackedAfter)?50:200);
        Score scores[2];
        std::vector<uint32_t> views[2];
        for(int e=0;e<2;++e) {
            app.mirrorBlit.draw(app.ctx.Get(),app.post[e].rtv.Get(),app.mirrors.eyes[e].srv,tile,tile);
            views[e]=app.snapshot(app.post[e],tile);
            scores[e]=score(app.optics[e],app.relative,views[e]);
        }
        if(!app.url.empty() && !firstLock && !views[0].empty()) {
            // Detect an obscured test scene without saving any mirror pixels.
            auto white=std::count_if(views[0].begin(),views[0].end(),[](uint32_t p){
                return (p&255)>210 && ((p>>8)&255)>210 && ((p>>16)&255)>210;
            });
            auto compositor=vr::VRCompositor();
            std::cout<<"Before playback left_white="<<white<<" grid="<<compositor->GetCurrentGridAlpha()
                     <<" fade="<<compositor->GetCurrentFadeColor().a
                     <<" scene="<<(compositor->GetLastFrameRenderer()==GetCurrentProcessId())<<std::endl;
        }
        if(app.showcase) {
            if(!output.empty() && now-firstLock>=6300 && !saved) {
                for(auto& eye:views) {
                    auto warm=std::count_if(eye.begin(),eye.end(),[](uint32_t pixel){
                        int r=(pixel>>16)&255,g=(pixel>>8)&255,b=pixel&255;
                        return r>215 && g>90 && b<195 && r>b+55;
                    });
                    if(warm<4000) return;
                }
                auto raw=app.snapshot(app.submitted[0],1536);
                writeBitmap(output+L"/original.bmp",1536,1536,raw.data());
                writeBitmap(output+L"/composite-left.bmp",tile,tile,views[0].data());
                writeBitmap(output+L"/composite-right.bmp",tile,tile,views[1].data());
                saved=true;
                std::cout<<"Showcase detected in both eyes"<<std::endl;
            }
            return;
        }
        double overlap=std::min(scores[0].overlap,scores[1].overlap);
        if(!output.empty() && !firstLock && !savedMask && overlap>0.05 && overlap<0.85) {
            auto mask=views[0];
            for(auto& px:mask) px=primary(px)?0xffffffffu:0xff000000u;
            writeBitmap(output+L"/partial-mask.bmp",tile,tile,mask.data());
            savedMask=true;
        }
        if(phase!=4) best[phase]=std::max(best[phase],overlap);
        if(!firstLock && overlap>0.85) firstLock=now;
        if(phase==4) {
            if(!scores[0].area && !scores[1].area) ++good[4];
        } else if(overlap>0.985) {
            if(phase==1 && movedAt && !trackedAfter) trackedAfter=now-movedAt;
            ++good[phase];
            char c=scores[0].color;
            if(c && c==scores[1].color && (colors.empty() || colors.back()!=c)) colors+=c;
            if(!saved && !output.empty() && phase==0 && (c=='B' || (!app.url.empty() && c))) {
                auto raw=app.snapshot(app.submitted[0],1536);
                writeBitmap(output+L"/scene.bmp",1536,1536,raw.data());
                writeBitmap(output+L"/left.bmp",tile,tile,views[0].data());
                writeBitmap(output+L"/right.bmp",tile,tile,views[1].data());
                saved=true;
            }
        }
        std::cout<<"stage="<<phase<<" overlap(L,R)="<<scores[0].overlap<<","<<scores[1].overlap
                 <<" area="<<scores[0].area<<","<<scores[1].area
                 <<" color="<<(scores[0].color?scores[0].color:'-')
                 <<" dashboard="<<vr::VROverlay()->IsDashboardVisible()<<std::endl;
    }
    int result(bool holdTest) {
        bool pass=colors.find("RGB")!=std::string::npos;
        std::cout<<"Stereo colors="<<colors<<std::endl;
        if(!holdTest) std::cout<<"Move to first aligned sample: "<<trackedAfter<<" ms"<<std::endl;
        const char* names[]={"initial","moved","one QR covered","only one QR left","lost / hidden","reacquired"};
        const char* holdNames[]={"no desktop QR","one QR on desktop","four QR on desktop","no desktop QR again"};
        for(int i=0;i<(holdTest?4:6);++i) {
            std::cout<<(holdTest?holdNames[i]:names[i])<<" good="<<good[i]<<" best="<<best[i]<<std::endl;
            pass &= good[i]>=2;
        }
        return pass?0:4;
    }
};
} // namespace

int wmain(int argc,wchar_t** argv) try {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool test=false,showcase=false,direct=false,holdTest=false;
    Validation validation;
    Comparison comparison;
    std::wstring recording;
    int duration=0;
    for(int i=1;i<argc;++i) {
        std::wstring a=argv[i];
        if(a==L"--direct-test") test=direct=true;
        else if(a==L"--hold-test") test=direct=holdTest=true;
        else if(a==L"--showcase") test=showcase=true;
        else if(a==L"--seconds" && i+1<argc) duration=std::stoi(argv[++i]);
        else if(a==L"--record" && i+1<argc) recording=argv[++i];
        else if(a==L"--evidence" && i+1<argc) validation.output=argv[++i];
        else return 2;
    }
    if(direct && showcase) return 2;
    Experiment app;
    app.silent=test; app.showcase=showcase;
    if(showcase) app.url="https://qr.vrcoverlay.test/showcase.html";
    app.holdTest=app.blankDesktop=holdTest;
    app.init();
    if(!recording.empty()) comparison.open(app,recording);
    auto start=GetTickCount64();
    int previousOffset=-100;
    if(showcase) validation.firstLock=start;
    while(app.events()) {
        auto now=GetTickCount64();
        if(duration>0 && now-start>=ULONGLONG(duration)*1000) break;
        if(test && !showcase) validation.update(app,now);
        if(!recording.empty()) {
            double t=std::clamp((double(now-start)-2600)/7400,0.,1.);
            double shift=0.5-0.5*cos(6.28318530718*t);
            app.x=0.22-0.38*shift; app.y=0.10-0.16*shift;
            app.yaw=0.16-0.35*shift; app.pitch=-0.05+0.12*shift;
            app.z=-2.0-0.26*shift;
        }
        auto second=int((now-start)/1000);
        if(direct) {
            // A disallowed path on the same host first, then the local test page. Jump while
            // three corners are covered, leaving only the timestamp signal.
            app.url=second<3 ? "https://qr.vrcoverlay.test/blocked.html" :
                               "https://qr.vrcoverlay.test/index.html";
            if(second>=3) {
                if(holdTest) second=validation.phase==0?second+20:std::max(0,second-7);
                else second+=validation.phase<3?20:35;
            }
            // Only the independent verifier reads this clock. The overlay
            // must recover it solely from the rendered integer QR seconds.
            const auto offset=second-int((now-start)/1000);
            if(offset!=previousOffset) {
                std::cout<<"Reference start_ms="<<start<<" since_ms="<<now
                         <<" offset_s="<<offset<<std::endl;
                previousOffset=offset;
            }
        }
        app.render(second);
        comparison.update(app,now-start);
        if(test && now-start>700) {
            validation.measure(app,now);
            if((validation.firstLock && now-validation.firstLock>(showcase?10800:12300)) || now-start>21000) break;
        }
    }
    if(!recording.empty()) {
        std::cout<<"Comparison frames="<<comparison.frames<<std::endl;
        if(comparison.frames!=240) return 6;
    }
    if(showcase) return validation.saved?0:5;
    return test ? validation.result(holdTest) : 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
