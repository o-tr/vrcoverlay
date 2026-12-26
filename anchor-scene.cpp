#include "vr-image.h"
#include "tests/test-panel.h"
#include "tests/sweep-ruler.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <chrono>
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
void triggerTest(const wchar_t* prefix) {
    wchar_t session[33]{};
    if(GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_SESSION",session,33)!=32)
        throw std::runtime_error("Missing isolated test session");
    auto trigger=OpenEventW(EVENT_MODIFY_STATE,FALSE,(std::wstring(prefix)+session).c_str());
    if(!trigger) throw std::runtime_error("Missing test HMD");
    SetEvent(trigger);
    CloseHandle(trigger);
}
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
    // Test-only scales immediately outside the screen. The missing
    // color channel goes to zero at the true edge of the scene.
    if(options.w>0 && k>0) {
        float2 d=(abs(st-.5)-.5)*float2(1,9.0/16);
        float gain=options.w>1?5:18;
        if(d.x>0 && d.x*gain<.72 && d.y<-.04) return float4(gain*d.x,1,1,1);
        if(d.y>0 && d.y*gain<.72 && d.x<-.04) return float4(1,gain*d.y,1,1);
    }
    if(k>0 && all(st>=0) && all(st<=1) && options.y<1) {
        if(options.z>2) {
            if(st.x<0.25 || st.x>0.75) return float4(0.04,0.06,0.09,1);
        } else {
            if(options.z>1 && (st.x>0.5 || st.y>0.5)) return float4(0.04,0.06,0.09,1);
            if(options.z>0 && st.x>0.8 && st.y<0.38) return float4(0.04,0.06,0.09,1);
        }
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
    test::Panel display;
    bool freshDisplay=false;
    Surface finalImage;
    int eyeWidth=1536,eyeHeight=1536;
    int viewWidth{},viewHeight{};
    bool dynamicResolution=false,reuseTexture=false,ignoreRecommendation=false,scaling=false;
    uint32_t recommendedWidth{},recommendedHeight{};
    bool bgra=false;
    int changeWidth{},changeHeight{};
    Quad plane,blit,eyeBlit[2];
    HWND window{};
    bool silent{},hidden{},showcase{},holdTest{},sweep{},walk{},occlusion{};
    std::string url="https://qr.overlaysync.test/index.html";
    int second=-1,occluded=0;
    double x=0.22,y=0.10,z=-2.0,yaw=0.16,pitch=-0.05,boardWidth=2.60;
    Transform home{},viewPose{};
    Pose world{};
    bool first=true;
    Pose relative{};
    Stereo optics{};
    void resizeEyes(int width,int height) {
        viewWidth=width;
        viewHeight=height;
        if(reuseTexture && submitted[0].tex && width<=eyeWidth && height<=eyeHeight) return;
        eyeWidth=width;
        eyeHeight=height;
        for(auto& eye:submitted) {
            eye={};
            eye.init(dev.Get(),width,height,bgra?DXGI_FORMAT_B8G8R8A8_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM,silent);
        }
    }
    // Follow SteamVR's actual recommendation independently of the driver.
    void updateResolution(bool playing) {
        if(!dynamicResolution) return;
        if(playing && !scaling) {
            triggerTest(L"Local\\OverlaySync-Resolution-");
            scaling=true;
        }
        uint32_t w{},h{};
        runtime.sys->GetRecommendedRenderTargetSize(&w,&h);
        if(w==recommendedWidth && h==recommendedHeight) return;
        if(w<512 || h<512 || w>4096 || h>4096) throw std::runtime_error("Test size out of range");
        recommendedWidth=w;
        recommendedHeight=h;
        if(!ignoreRecommendation && (w!=unsigned(viewWidth) || h!=unsigned(viewHeight))) resizeEyes(w,h);
        std::cout<<"Resolution eye="<<eyeWidth<<"x"<<eyeHeight<<" view="<<viewWidth<<"x"<<viewHeight
                 <<" recommended="<<w<<"x"<<h<<" at_ms="<<GetTickCount64()<<std::endl;
    }
    void init() {
        auto sys=runtime.sys;
        char model[256]{};
        sys->GetStringTrackedDeviceProperty(0,vr::Prop_ModelNumber_String,model,sizeof model);

        if(std::string(model)!="OverlaySync Test HMD")
            throw std::runtime_error("Automatic test requires the selected dummy HMD");
        int32_t index=-1;
        sys->GetDXGIOutputInfo(&index);
        ComPtr<IDXGIFactory1> factory;
        checked(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter> adapter;
        if(index>=0) checked(factory->EnumAdapters(index,&adapter));
        checked(D3D11CreateDevice(adapter.Get(),adapter?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_HARDWARE,
            nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx));
        if(!silent) {
            int width=std::min(3*panel,GetSystemMetrics(SM_CXSCREEN)-40);
            width-=width%3;
            RECT r{0,0,width,width/3};
            DWORD style=WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
            AdjustWindowRect(&r,style,FALSE);
            window=CreateWindowExW(0,L"STATIC",
                L"OverlaySync    |    1   Scene (left)      2   SteamVR (left)      3   SteamVR (right)    |    Arrows: move    Q/E: tilt    W/S: depth    H: hide    C: 4/3/1 QR    Esc: close",
                style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            if(!window) throw std::runtime_error("Preview window failed");
            DXGI_SWAP_CHAIN_DESC d{};
            d.BufferDesc.Width=panel*3; d.BufferDesc.Height=panel;
            d.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            d.BufferCount=2;
            d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
            d.SampleDesc.Count=1; d.Windowed=TRUE; d.OutputWindow=window;
            d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
            checked(factory->CreateSwapChain(dev.Get(),&d,&swap));
            ComPtr<ID3D11Texture2D> back;
            checked(swap->GetBuffer(0,IID_PPV_ARGS(&back)));
            checked(dev->CreateRenderTargetView(back.Get(),nullptr,&target));
            ShowWindow(window,SW_SHOW);
            if(!IsWindowVisible(window)) ShowWindow(window,SW_SHOW);
            GetClientRect(window,&r);
            std::cout<<"Scene window visible="<<IsWindowVisible(window)<<" client="<<r.right<<"x"<<r.bottom<<std::endl;
        }
        if(!display.init(dev.Get(),false)) throw std::runtime_error("Missing test display output");
        finalImage.init(dev.Get(),test::Panel::side*2,test::Panel::side,DXGI_FORMAT_R8G8B8A8_UNORM);
        resizeEyes(eyeWidth,eyeHeight);
        for(int e=0;e<2;++e) {
            const auto code=std::string(R"(
                Texture2D img:register(t0); SamplerState samp:register(s0);
                float4 ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
                    uv.x=uv.x*.5+)")+(e?"0.5":"0.0")+R"(;
                    return img.Sample(samp,uv);
                })";
            eyeBlit[e].init(dev.Get(),code.c_str());
            post[e].init(dev.Get(),tile,tile,DXGI_FORMAT_R8G8B8A8_UNORM,true);
            // Derive test rays from the projection matrix independently
            // of the viewer, which consumes the raw per-eye tangents.
            auto id=vr::EVREye(e);
            const auto projection=sys->GetProjectionMatrix(id,.01f,100.f);
            const auto& p=projection.m;
            optics[e]={Transform::from(sys->GetEyeToHeadTransform(id)),
                       (p[0][2]-1)/p[0][0],(p[0][2]+1)/p[0][0],
                       -(p[1][2]+1)/p[1][1],-(p[1][2]-1)/p[1][1],tile,tile};
            const auto& view=optics[e];
            std::cout<<"Test projection "<<e<<" bounds="<<view.left<<","<<view.right<<","
                     <<view.top<<","<<view.bottom<<" origin="<<view.eye.o.x<<std::endl;
        }
        boardTexture.init(dev.Get(),frameW,frameH,DXGI_FORMAT_B8G8R8A8_UNORM);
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
        return silent || IsWindow(window)!=FALSE;
    }

    void render(int time) {
        if(time!=second) {
            second=time;
            std::vector<uint8_t> gray;
            directFrame(gray,url,time);
            std::vector<uint32_t> image;
            image.reserve(gray.size());
            for(auto value:gray) image.push_back(0xff000000u | value*0x010101u);
            ctx->UpdateSubresource(boardTexture.tex.Get(),0,nullptr,image.data(),frameW*4,0);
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
        world={m,boardWidth};
        viewPose=h;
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
            u.options[3]=walk?2.f:float(sweep);
            ctx->UpdateSubresource(parameters.Get(),0,nullptr,&u,0,0);
            ctx->PSSetConstantBuffers(0,1,parameters.GetAddressOf());
            vr::VRTextureBounds_t bounds{0,0,float(viewWidth)/eyeWidth,float(viewHeight)/eyeHeight};
            if(viewWidth<eyeWidth || viewHeight<eyeHeight) {
                const float black[4]{};
                ctx->ClearRenderTargetView(submitted[e].rtv.Get(),black);
            }
            plane.draw(ctx.Get(),submitted[e].rtv.Get(),boardTexture.srv.Get(),viewWidth,viewHeight);
            vr::Texture_t texture{submitted[e].tex.Get(),vr::TextureType_DirectX,vr::ColorSpace_Gamma};
            auto error=c->Submit(vr::EVREye(e),&texture,reuseTexture?&bounds:nullptr);
            if(error) throw std::runtime_error("Scene submit failed: "+std::to_string(error));
        }
        ctx->Flush();
        freshDisplay=display.sample(ctx.Get(),finalImage.tex.Get());
        if(!silent) {
            blit.draw(ctx.Get(),target.Get(),submitted[0].srv.Get(),panel,panel);
            for(int i=0;i<2;++i)
                eyeBlit[i].draw(ctx.Get(),target.Get(),finalImage.srv.Get(),panel,panel,(i+1)*panel);
            checked(swap->Present(0,0));
        }
    }
    ~Experiment(){if(window && IsWindow(window)) DestroyWindow(window);}

    std::vector<uint32_t> snapshot(Surface& surface) {
        D3D11_TEXTURE2D_DESC desc{};
        surface.tex->GetDesc(&desc);
        const int width=desc.Width,height=desc.Height;
        const bool blueFirst=desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM;
        ctx->CopyResource(surface.stage.Get(),surface.tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        std::vector<uint32_t> result(width*height);
        checked(ctx->Map(surface.stage.Get(),0,D3D11_MAP_READ,0,&map));
        for(int row=0;row<height;++row) {
            auto src=static_cast<const BYTE*>(map.pData)+row*map.RowPitch;
            for(int col=0;col<width;++col) {
                auto p=src+4*col;
                result[row*width+col]=0xff000000u|(p[blueFirst?2:0]<<16)|(p[1]<<8)|p[blueFirst?0:2];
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

// Test-only, restricted to the synthetic HMD scene. Read back two
// identically cropped views of this app's submitted left eye and the test display.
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
        app.eyeBlit[0].draw(ctx,surface.rtv.Get(),app.finalImage.srv.Get(),768,768,768);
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

// Move the game camera while the HMD remains stationary. Keep the
// trajectory and ground truth exclusively in the test scene.
struct Walk {
    using Clock=std::chrono::steady_clock;
    Clock::time_point start{};
    test::Ruler ruler;
    double time{},vx{},distance=2.,speed=1.1,forwardSpeed=1.15;
    std::vector<double> lag,strafe,depth,turn,stopped;
    void update(Experiment& app) {
        const auto now=Clock::now();
        if(!start.time_since_epoch().count()) {
            if(!ruler.init(app.dev.Get())) throw std::runtime_error("Could not initialize motion ruler");
            ruler.recordEdges=true;
            start=now;
        }
        time=std::chrono::duration<double>(now-start).count();
        auto triangle=[](double t) {
            return std::clamp(t,0.,.5)-std::clamp(t-.5,0.,1.)+std::clamp(t-1.5,0.,.5);
        };
        // Two side steps with abrupt reversals, forward/back, then a
        // smooth stick turn about the camera (not the board center).
        double t=std::clamp(time-.6,0.,4.);
        const auto phase=std::fmod(t,2.);
        vx=t>0 && t<4 ? (phase<.5 || phase>=1.5 ? -speed : speed) : 0;
        const auto x=.22-speed*triangle(phase);
        const auto z=-distance-forwardSpeed*(triangle(time-5)+triangle(time-7));
        const auto angle=.62*triangle(time-9.4);
        app.x=cos(angle)*x+sin(angle)*z;
        app.z=-sin(angle)*x+cos(angle)*z;
        app.yaw=.16+angle;
    }
    void sample(const Experiment& app,const Pose& actual,double error) {
        // Check the final panel image too: OpenVR can be displaying
        // a different scene frame than the one just submitted above.
        ruler.poll(app.ctx.Get());
        if(app.freshDisplay) ruler.submit(app.ctx.Get(),app.finalImage.tex.Get(),int(time*1000));
        if(vx!=0) {
            strafe.push_back(error);
            double phase=std::fmod(time-.6+.5,1.);
            if(time>.85 && phase>.25) {
                auto delta=app.home.unrotate(app.world.plane.o-actual.plane.o);
                lag.push_back(std::abs(1000*delta.x/vx));
            }
        } else if(time>=5 && time<9) depth.push_back(error);
        else if(time>=9.4 && time<11.4) turn.push_back(error);
        else if(time>11.65 || (time>4.85 && time<5) || (time>9.25 && time<9.4))
            stopped.push_back(error);
    }
    bool result(const Experiment& app,int missing) {
        auto report=[](const char* name,std::vector<double>& data) {
            std::sort(data.begin(),data.end());
            if(data.empty()) return 1e6;
            const double p95=data[data.size()*95/100];
            std::cout<<"Walk "<<name<<" n="<<data.size()<<" p50="<<data[data.size()/2]
                     <<" p95="<<p95<<" max="<<data.back()<<std::endl;
            return p95;
        };
        // Convert horizontal lag to milliseconds only at constant velocity.
        // Use the center depth of each edge (the small pitch tilts it).
        std::vector<double> delayMs,absolute,sideEdges,depthEdges,turnEdges,stillEdges;
        int lastTime=-1;
        for(auto e:ruler.edges) {
            // Worst visible edge across both eyes per displayed frame.
            // The public pose and game camera are sampled at other times.
            auto& group=e.time<600 ? stillEdges : e.time<4600 ? sideEdges :
                e.time<5000 ? stillEdges : e.time<9000 ? depthEdges :
                e.time<9400 ? stillEdges : e.time<11400 ? turnEdges : stillEdges;
            if(e.time!=lastTime) {group.push_back(0.);lastTime=e.time;}
            group.back()=std::max(group.back(),std::abs(e.delta));
            if(e.vertical) continue;
            const auto t=e.time*.001-.6;
            const auto phase=std::fmod(t,2.);
            if(t<.25 || t>=4 || std::fmod(t+.5,1.)<.25) continue;
            const auto velocity=phase<.5 || phase>=1.5 ? -speed : speed;
            const auto edgeDepth=distance+(e.reverse?.5:-.5)*app.boardWidth*sin(.16);
            const auto& view=app.optics[e.eye];
            const auto delay=-1000*e.delta*edgeDepth*(view.right-view.left)/(velocity*ruler.side);
            delayMs.push_back(delay);
            absolute.push_back(std::abs(delay));
        }
        report("display_ms",delayMs);
        const auto optical=report("display_abs_ms",absolute);
        const auto delay=report("pose_ms",lag);
        report("pose_side_px",strafe);
        report("pose_depth_px",depth);
        report("pose_turn_px",turn);
        const auto rest=report("pose_stop_px",stopped);
        const auto side=report("side_px",sideEdges),forward=report("depth_px",depthEdges);
        const auto yaw=report("turn_px",turnEdges),stationary=report("stop_px",stillEdges);
        std::cout<<"Walk missing="<<missing<<std::endl;
        ruler.verify(std::cout);
        for(const auto& edges:ruler.errors)
            if(edges.size()<5000 || edges[edges.size()*95/100]>10) return false;
        return ruler.frames>=800 && sideEdges.size()>250 && depthEdges.size()>250 && turnEdges.size()>120 &&
               delayMs.size()>500 && optical<20 && !missing && lag.size()>=80 && delay<45 &&
               side<15 && forward<15 && yaw<18 && rest<4 && stationary<4;
    }
};

// Verify the public OpenVR placement independently from the decoder.
struct Sweep {
    Walk walk;
    vr::VROverlayHandle_t handle{};
    std::vector<double> errors;
    double turn{},nod{},roll{},worst{},worstShift{};
    V3 travel{};
    int missing{};
    void start(bool turnHead) {
        if(vr::VROverlay()->FindOverlay("overlaysync.phase0",&handle))
            throw std::runtime_error("Missing isolated sweep test overlay");
        if(turnHead) triggerTest(L"Local\\OverlaySync-Sweep-");
    }
    void sample(const Experiment& app,ULONGLONG elapsed) {
        if(!handle) start(app.sweep);
        auto api=vr::VROverlay();
        vr::HmdMatrix34_t m{};
        vr::ETrackingUniverseOrigin origin{};
        float width{};
        auto& h=app.viewPose;
        auto z=app.home.unrotate(h.z);
        turn=std::max(turn,std::abs(std::atan2(z.x,z.z)));
        nod=std::max(nod,std::asin(std::clamp(std::abs(z.y),0.,1.)));
        roll=std::max(roll,std::abs(std::atan2(dot(app.home.y,h.x),dot(app.home.y,h.y))));
        auto shift=app.home.unrotate(h.o-app.home.o);
        travel.x=std::max(travel.x,std::abs(shift.x));
        travel.y=std::max(travel.y,std::abs(shift.y));
        travel.z=std::max(travel.z,std::abs(shift.z));
        if(!api->IsOverlayVisible(handle) || api->GetOverlayTransformAbsolute(handle,&origin,&m) ||
           origin!=vr::TrackingUniverseStanding || api->GetOverlayWidthInMeters(handle,&width)) {
            ++missing;
            return;
        }
        const Pose actual{Transform::from(m),width};
        worstShift=std::max(worstShift,norm(actual.plane.o-app.world.plane.o));
        double error=-1;
        for(auto eye:app.optics) {
            eye.width=eye.height=1536;
            eye.eye=h*eye.eye;
            for(double x:{-.5,0.,.5}) for(double y:{-.28125,0.,.28125}) {
                const auto point=app.world.point({x,y});
                if(eye.eye.unrotate(point-eye.eye.o).z>-.05) continue;
                auto p=eye.project(point);
                if(p.x<0 || p.x>=eye.width || p.y<0 || p.y>=eye.height) continue;
                auto q=eye.project(actual.point({x,y}));
                error=std::max(error,std::hypot(q.x-p.x,q.y-p.y));
            }
        }
        if(error>=0) {
            if(app.walk) {walk.sample(app,actual,error);return;}
            if(error>worst+.2) std::cout<<"Sweep peak ms="<<elapsed<<" px="<<error<<std::endl;
            errors.push_back(error);
            worst=std::max(error,worst);
        }
    }
    int result() {
        if(errors.size()<100) return 5;
        std::sort(errors.begin(),errors.end());
        const auto p95=errors[errors.size()*95/100];
        constexpr double deg=180/3.14159265;
        std::cout<<"Sweep frames="<<errors.size()<<" missing="<<missing<<" turn="<<turn*deg
                 <<" pitch="<<nod*deg<<" roll="<<roll*deg
                 <<" travel="<<travel.x<<","<<travel.y<<","<<travel.z
                 <<"m p95="<<p95<<"px max="<<worst<<"px center="<<worstShift<<"m"<<std::endl;
        const bool moved=turn>1 && nod>.15 && roll>.08 && travel.x>.1 && travel.y>.03 && travel.z>.06;
        return moved && missing==0 && p95<3 && worst<6 ? 0 : 5;
    }
};

struct Validation {
    Sweep motion;
    std::wstring output;
    ULONGLONG firstLock{},sampleAt{};
    int good[6]{};
    double best[6]{};
    ULONGLONG movedAt=0,trackedAfter=0;
    std::string colors;
    int phase=0;
    int hideMs=10000,closeMs=60000;
    bool saved=false,savedMask=false;
    Surface centers;
    ULONGLONG lastColorAt=0,nextColorAt=0;
    char lastColor=0;
    // The local URL test movie changes R -> G -> B each second. Read the
    // two composited eye centers together. This sees browser, capture and
    // compositor latency, independently of the player's currentTime value.
    void sampleColor(Experiment& app) {
        const auto now=GetTickCount64();
        if(app.url.empty() || (!firstLock && !app.sweep && !app.walk && !app.occlusion) || now<nextColorAt) return;
        nextColorAt=now+25;
        if(app.hidden) {lastColor=0;return;}
        if(!centers.tex) centers.init(app.dev.Get(),2,1,DXGI_FORMAT_R8G8B8A8_UNORM,true);
        auto ctx=app.ctx.Get();
        for(int e=0;e<2;++e)
            app.eyeBlit[e].draw(ctx,centers.rtv.Get(),app.finalImage.srv.Get(),1,1,e);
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
        app.updateResolution(firstLock!=0);
        if(!firstLock) return;
        auto elapsed=now-firstLock;
        if(app.changeWidth && elapsed>=1100) {
            app.resizeEyes(app.changeWidth,app.changeHeight);
            app.changeWidth=0;
        }
        if(app.occlusion) {
            app.hidden=(elapsed>=1000 && elapsed<13000) || elapsed>=17000;
            return;
        }
        if(app.walk) {
            motion.walk.update(app);
            return;
        }
        if(app.sweep) {
            app.occluded=elapsed>=3000 && elapsed<7000?2:0;
            return;
        }
        if(app.holdTest) {
            // Hide the center, restore it, then hide it again. A seek needs a
            // fresh center. Maintaining the pose only needs the corners.
            if(elapsed>=4750 && phase==0) {app.occluded=2;phase=1;}
            if(elapsed>=7250 && phase==1) {app.occluded=3;phase=2;}
            if(elapsed>=8900 && phase==2) app.occluded=0;
            if(elapsed>=9600 && phase==2) {app.occluded=2;phase=3;}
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
        if(app.occlusion) {
            if(!firstLock) {
                sampleColor(app);
                if(lastColor) {firstLock=now; motion.start(false);}
                return;
            }
            // Check actual visibility, including every frame in both gaps.
            const bool shown=vr::VROverlay()->IsOverlayVisible(motion.handle);
            const auto elapsed=now-firstLock;
            if(shown!=(phase%2==0)) {
                std::cout<<"Conceal shown="<<shown<<" elapsed_ms="<<elapsed<<std::endl;
                const int earliest[]={700+hideMs,13000,16700+hideMs};
                const int latest[]={1300+hideMs,15800,17300+hideMs};
                if(phase>=3 || elapsed<earliest[phase] || elapsed>latest[phase])
                    throw std::runtime_error("Unexpected overlay visibility");
                ++phase;
            }
            return;
        }
        if(app.sweep || app.walk) {
            // A full image readback stalls the scene just before the turn.
            // The two center pixels suffice to see the RGB test movie begin.
            if(firstLock) motion.sample(app,now-firstLock);
            else {
                sampleColor(app);
                if(lastColor) firstLock=now;
            }
            return;
        }
        sampleColor(app);
        if(now<sampleAt) return;
        sampleAt=now+((phase==1 && !trackedAfter)?50:200);
        Score scores[2];
        std::vector<uint32_t> views[2];
        for(int e=0;e<2;++e) {
            app.eyeBlit[e].draw(app.ctx.Get(),app.post[e].rtv.Get(),app.finalImage.srv.Get(),tile,tile);
            views[e]=app.snapshot(app.post[e]);
            scores[e]=score(app.optics[e],app.relative,views[e]);
        }
        if(!app.url.empty() && !firstLock && !views[0].empty()) {
            // Detect an obscured test scene without saving any pixels.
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
                auto raw=app.snapshot(app.submitted[0]);
                writeBitmap(output+L"/original.bmp",app.eyeWidth,app.eyeHeight,raw.data());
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
        best[phase]=std::max(best[phase],overlap);
        if(!firstLock && overlap>0.85) firstLock=now;
        if(overlap>0.985) {
            if(phase==1 && movedAt && !trackedAfter) trackedAfter=now-movedAt;
            ++good[phase];
            char c=scores[0].color;
            if(c && c==scores[1].color && (colors.empty() || colors.back()!=c)) colors+=c;
            if(!saved && !output.empty() && phase==0 && (c=='B' || (!app.url.empty() && c))) {
                auto raw=app.snapshot(app.submitted[0]);
                writeBitmap(output+L"/scene.bmp",app.eyeWidth,app.eyeHeight,raw.data());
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
        const char* names[]={"initial","moved","one QR covered","only one QR left","short occlusion","reacquired"};
        const char* holdNames[]={"VR only","one corner","center restored","one corner again"};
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
    bool test=false,showcase=false,direct=false,holdTest=false,sweep=false,walk=false,distant=false,occlusion=false,bgra=false;
    int eyeWidth=1536,eyeHeight=1536,changeWidth=0,changeHeight=0;
    bool dynamicResolution=false,reuseTexture=false,ignoreRecommendation=false;
    Validation validation;
    Comparison comparison;
    std::wstring recording;
    int duration=0;
    for(int i=1;i<argc;++i) {
        std::wstring a=argv[i];
        if(a==L"--direct-test") test=direct=true;
        else if(a==L"--hold-test") test=direct=holdTest=true;
        else if(a==L"--eye-size" && i+2<argc) {
            eyeWidth=std::stoi(argv[++i]);eyeHeight=std::stoi(argv[++i]);
            if(eyeWidth<512 || eyeWidth>4096 || eyeHeight<512 || eyeHeight>4096) return 2;
        }
        else if(a==L"--resize" && i+2<argc) {
            changeWidth=std::stoi(argv[++i]);changeHeight=std::stoi(argv[++i]);
            if(changeWidth<512 || changeWidth>4096 || changeHeight<512 || changeHeight>4096) return 2;
        }
        else if(a==L"--bgra") bgra=true;
        else if(a==L"--dynamic-resolution") dynamicResolution=true;
        else if(a==L"--reuse-texture") reuseTexture=true;
        else if(a==L"--ignore-recommendation") ignoreRecommendation=true;
        else if(a==L"--sweep-test") test=direct=sweep=true;
        else if(a==L"--walk-test") test=direct=walk=true;
        else if(a==L"--walk-far") test=direct=walk=distant=true;
        else if(a==L"--occlusion-test") test=direct=occlusion=true;
        else if(a==L"--expect-timeouts" && i+2<argc) {
            const int hide=std::stoi(argv[++i]),close=std::stoi(argv[++i]);
            if(hide<1 || hide>10 || close<14 || close>60) return 2;
            validation.hideMs=hide*1000;
            validation.closeMs=close*1000;
        }
        else if(a==L"--showcase") test=showcase=true;
        else if(a==L"--seconds" && i+1<argc) duration=std::stoi(argv[++i]);
        else if(a==L"--record" && i+1<argc) recording=argv[++i];
        else if(a==L"--evidence" && i+1<argc) validation.output=argv[++i];
        else return 2;
    }
    if((direct && showcase) || (int(sweep)+holdTest+walk+occlusion>1) ||
       ((reuseTexture || ignoreRecommendation) && !dynamicResolution) ||
       (reuseTexture && ignoreRecommendation) ||
       (dynamicResolution && (!direct || changeWidth))) return 2;
    Experiment app;
    app.silent=test; app.showcase=showcase;
    if(showcase) app.url="https://qr.overlaysync.test/showcase.html";
    app.holdTest=holdTest; app.sweep=sweep; app.walk=walk; app.occlusion=occlusion;
    app.eyeWidth=eyeWidth;app.eyeHeight=eyeHeight;app.bgra=bgra;
    app.changeWidth=changeWidth;app.changeHeight=changeHeight;
    app.dynamicResolution=dynamicResolution;app.reuseTexture=reuseTexture;
    app.ignoreRecommendation=ignoreRecommendation;
    if(distant) {
        app.boardWidth=8;app.y=1.4;app.z=-11.5;
        validation.motion.walk.distance=-app.z;
        validation.motion.walk.speed=validation.motion.walk.forwardSpeed=6.4;
    }
    app.init();
    if(!recording.empty()) comparison.open(app,recording);
    auto start=GetTickCount64();
    int previousOffset=-100;
    bool waiting=direct;
    if(showcase) validation.firstLock=start;
    while(app.events()) {
        auto now=GetTickCount64();
        if(waiting) {
            // Give the viewer all three seconds of the blocked path even
            // on a cold start. No scene pose or clock is shared with it.
            vr::VROverlayHandle_t overlay{};
            if(vr::VROverlay()->FindOverlay("overlaysync.phase0",&overlay)) {
                if(now-start>14000) throw std::runtime_error("No test overlay");
                app.url="https://qr.overlaysync.test/blocked.html";
                app.render(0);
                continue;
            }
            waiting=false;
            start=now;
        }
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
            // Exercise a disallowed URL before the local test page. Seek with
            // the center visible, then coast while only static corners remain.
            app.url=second<3 ? "https://qr.overlaysync.test/blocked.html" :
                               "https://qr.overlaysync.test/index.html";
            if(second>=3) {
                if(occlusion) second=(second+20)%60;
                else if(holdTest) second=validation.phase<2?second+20:std::max(0,second-7);
                else second+=validation.phase<2?20:35;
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
            if((validation.firstLock && now-validation.firstLock>(occlusion?19500+validation.closeMs:showcase?10800:12300)) ||
               now-start>(occlusion?90000:21000)) break;
        }
    }
    if(!recording.empty()) {
        std::cout<<"Comparison frames="<<comparison.frames<<std::endl;
        if(comparison.frames!=240) return 6;
    }
    if(occlusion) return validation.phase==3?0:5;
    if(walk) return validation.motion.walk.result(app,validation.motion.missing)?0:5;
    if(sweep) return validation.motion.result();
    if(showcase) return validation.saved?0:5;
    return test ? validation.result(holdTest) : 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
