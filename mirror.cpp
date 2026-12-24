#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "vendor/openvr.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace vr;
static void check(HRESULT hr) {
    if(FAILED(hr)) throw std::runtime_error("D3D HRESULT "+std::to_string(hr));
}
static void check(EVROverlayError e) {
    if(e) throw std::runtime_error(VROverlay()->GetOverlayErrorNameFromEnum(e));
}
struct Runtime {
    IVRSystem* sys;
    explicit Runtime(bool scene) {
        EVRInitError error{};
        sys=VR_Init(&error,scene ? VRApplication_Scene : VRApplication_Overlay);
        if(!sys) throw std::runtime_error(VR_GetVRInitErrorAsEnglishDescription(error));
    }
    ~Runtime(){VR_Shutdown();}
};

struct Eye {
    ID3D11ShaderResourceView* srv{};
    D3D11_TEXTURE2D_DESC desc{};
    ~Eye(){if(srv) VRCompositor()->ReleaseMirrorTextureD3D11(srv);}
    void acquire(EVREye eye, ID3D11Device* device) {
        void* p=nullptr;
        auto e=VRCompositor()->GetMirrorTextureD3D11(eye,device,&p);
        if(e || !p) throw std::runtime_error("GetMirrorTextureD3D11 error "+std::to_string(e));
        srv=static_cast<ID3D11ShaderResourceView*>(p);
        ComPtr<ID3D11Resource> res;
        srv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        check(res.As(&tex));
        tex->GetDesc(&desc);
        float l,r,t,b;
        VRSystem()->GetProjectionRaw(eye,&l,&r,&t,&b);
        std::cout<<(eye==Eye_Left?"Left":"Right")<<" mirror="<<desc.Width<<"x"<<desc.Height
                 <<" format="<<desc.Format<<" raw="<<l<<","<<r<<","<<t<<","<<b
                 <<" FOV(deg)="<<std::abs(std::atan(r)-std::atan(l))*57.29578
                 <<"x"<<std::abs(std::atan(b)-std::atan(t))*57.29578<<std::endl;
    }
};

struct Marker {
    VROverlayHandle_t handle{};
    bool shown=false;
    bool protectedFlag=false;
    void show(bool value) {
        if(value==shown) return;
        auto api=VROverlay();
        if(!handle) {
            check(api->CreateOverlay(protectedFlag?"vrcoverlay.mirror.test.flag":"vrcoverlay.mirror.test","Mirror test",&handle));
            if(protectedFlag) {
                check(api->SetOverlayFlag(handle,VROverlayFlags_ProtectedContent,true));
                bool enabled=false;
                check(api->GetOverlayFlag(handle,VROverlayFlags_ProtectedContent,&enabled));
                std::cout<<"ProtectedContent accepted="<<enabled<<std::endl;
            }
            HmdMatrix34_t pose{{{1,0,0,0},{0,1,0,0},{0,0,1,-1}}};
            check(api->SetOverlayTransformTrackedDeviceRelative(handle,k_unTrackedDeviceIndex_Hmd,&pose));
            check(api->SetOverlayWidthInMeters(handle,0.4f));
            std::vector<UINT> pixels(128*128,0xffff00ff);
            for(int i=0;i<128;++i) for(int j=0;j<128;++j)
                if(abs(i-64)<3 || abs(j-64)<3) pixels[i*128+j]=0xffffffff;
            check(api->SetOverlayRaw(handle,pixels.data(),128,128,4));
        }
        check(value?api->ShowOverlay(handle):api->HideOverlay(handle));
        shown=value;
    }
    ~Marker(){if(handle) VROverlay()->DestroyOverlay(handle);}
};

// Only used in the virtual HMD test. The normal viewer never submits scene frames.
struct TestScene {
    ComPtr<ID3D11Texture2D> colors[2];
    void start(ID3D11Device* dev) {
        for(int i=0;i<2;++i) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width=d.Height=512; d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
            d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
            std::vector<UINT> pixels(512*512);
            for(int y=0;y<512;++y) for(int x=0;x<512;++x) {
                bool grid=(x%64<3 || y%64<3);
                pixels[y*512+x]=grid ? 0xffcccccc : (i ? 0xff309020 : 0xffc05020);
            }
            D3D11_SUBRESOURCE_DATA data{pixels.data(),512*4,0};
            check(dev->CreateTexture2D(&d,&data,&colors[i]));
        }
    }
    void draw() {
        TrackedDevicePose_t pose{};
        auto c=VRCompositor();
        auto e=c->WaitGetPoses(&pose,1,nullptr,0);
        if(e) throw std::runtime_error("WaitGetPoses error "+std::to_string(e));
        for(int i=0;i<2;++i) {
            Texture_t t{colors[i].Get(),TextureType_DirectX,ColorSpace_Gamma};
            e=c->Submit(EVREye(i),&t);
            if(e) throw std::runtime_error("Submit error "+std::to_string(e));
        }
    }
};

constexpr char shader[]=R"(
struct V {float4 p:SV_POSITION;float2 uv:TEXCOORD;};
V vs(uint id:SV_VertexID){
    V v; v.uv=float2((id<<1)&2,id&2);
    v.p=float4(v.uv*float2(2,-2)+float2(-1,1),0,1);return v;
}
Texture2D eye:register(t0);SamplerState linearSampler:register(s0);
float4 ps(V v):SV_TARGET{return float4(eye.Sample(linearSampler,v.uv).rgb,1);}
)";
ComPtr<ID3DBlob> compile(const char* name,const char* profile) {
    ComPtr<ID3DBlob> code,errors;
    HRESULT hr=D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,name,profile,0,0,&code,&errors);
    if(errors) std::cerr<<(const char*)errors->GetBufferPointer();
    check(hr);
    return code;
}

constexpr UINT width=1200,height=600;
struct Display {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11Texture2D> back,readback;
    ComPtr<ID3D11RenderTargetView> target;
    HWND window{};
    void start(bool silent) {
        RECT r{0,0,width,height};
        DWORD style=WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
        AdjustWindowRect(&r,style,FALSE);
        window=CreateWindowExW(0,L"STATIC",L"SteamVR   |   Left   /   Right    |    M: marker    Esc: exit",
            style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!window) throw std::runtime_error("Cannot create preview window");
        int32_t index=-1;
        VRSystem()->GetDXGIOutputInfo(&index);
        ComPtr<IDXGIFactory1> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter> adapter;
        if(index>=0) check(factory->EnumAdapters(index,&adapter));
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferDesc.Width=width; sd.BufferDesc.Height=height;
        sd.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count=1; sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount=2; sd.Windowed=TRUE; sd.OutputWindow=window;
        sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        check(D3D11CreateDeviceAndSwapChain(adapter.Get(),adapter?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_HARDWARE,
            nullptr,0,nullptr,0,D3D11_SDK_VERSION,&sd,&swap,&dev,nullptr,&ctx));
        check(swap->GetBuffer(0,IID_PPV_ARGS(&back)));
        check(dev->CreateRenderTargetView(back.Get(),nullptr,&target));
        auto v=compile("vs","vs_5_0"),p=compile("ps","ps_5_0");
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        check(dev->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs));
        check(dev->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps));
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D11_SAMPLER_DESC s{};
        s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;
        ComPtr<ID3D11SamplerState> sampler;
        check(dev->CreateSamplerState(&s,&sampler));
        ctx->PSSetSamplers(0,1,sampler.GetAddressOf());
        if(!silent) ShowWindow(window,SW_SHOW);
    }
    void draw(Eye* eyes) {
        ctx->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);
        const float black[4]{};
        ctx->ClearRenderTargetView(target.Get(),black);
        for(int i=0;i<2;++i) {
            auto& d=eyes[i].desc;
            float scale=600.f/std::max(d.Width,d.Height);
            float w=d.Width*scale,h=d.Height*scale;
            D3D11_VIEWPORT vp{600.f*i+(600-w)/2,(600-h)/2,w,h,0,1};
            ctx->RSSetViewports(1,&vp);
            ctx->PSSetShaderResources(0,1,&eyes[i].srv);
            ctx->Draw(3,0);
        }
        ID3D11ShaderResourceView* empty=nullptr;
        ctx->PSSetShaderResources(0,1,&empty);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
    void measure(int* magenta,int* background,std::string* sequence=nullptr) {
        if(!readback) {
            D3D11_TEXTURE2D_DESC d{};
            back->GetDesc(&d);
            d.BindFlags=d.MiscFlags=0; d.Usage=D3D11_USAGE_STAGING;
            d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            check(dev->CreateTexture2D(&d,nullptr,&readback));
        }
        ctx->CopyResource(readback.Get(),back.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check(ctx->Map(readback.Get(),0,D3D11_MAP_READ,0,&map));
        if(sequence) {
            for(int i=0;i<2;++i) {
                int rgb[3]{};
                for(int y=280;y<320;++y) {
                    auto row=(const BYTE*)map.pData+map.RowPitch*y;
                    for(int x=280;x<320;++x) for(int c=0;c<3;++c)
                        rgb[c]+=row[(600*i+x)*4+c];
                }
                for(int c=0;c<3;++c) {
                    if(rgb[c]>1600*165 && rgb[(c+1)%3]<1600*60 && rgb[(c+2)%3]<1600*60) {
                        char color="RGB"[c];
                        if(sequence[i].empty() || sequence[i].back()!=color) sequence[i]+=color;
                    }
                }
            }
            ctx->Unmap(readback.Get(),0);
            return;
        }
        for(UINT y=0;y<height;y+=2) {
            auto row=(const BYTE*)map.pData+map.RowPitch*y;
            for(UINT x=0;x<width;x+=2) {
                auto p=row+x*4;
                int side=x/600;
                if(p[0]>175 && p[1]<80 && p[2]>175) ++magenta[side];
                if(side ? p[1]>p[2]+25 : p[2]>p[1]+25) ++background[side];
            }
        }
        ctx->Unmap(readback.Get(),0);
    }
    ~Display(){if(IsWindow(window)) DestroyWindow(window);}
};

int main(int argc,char** argv) try {
    std::string mode=argc>1 ? argv[1] : "";
    if(mode=="--status") {
        EVRInitError e{};
        auto system=VR_Init(&e,VRApplication_Background);
        if(!system) {std::cerr<<VR_GetVRInitErrorAsEnglishDescription(e)<<std::endl;return 1;}
        TrackedDevicePose_t head{};
        system->GetDeviceToAbsoluteTrackingPose(TrackingUniverseStanding,0,&head,1);
        auto comp=VRCompositor();
        auto apps=VRApplications();
        std::cout<<"focus="<<(comp?comp->GetCurrentSceneFocusProcess():0)
            <<" scene="<<(apps?apps->GetCurrentSceneProcessId():0)
            <<" hmdConnected="<<head.bDeviceIsConnected<<" poseValid="<<head.bPoseIsValid
            <<" tracking="<<int(head.eTrackingResult)<<" dashboard="<<VROverlay()->IsDashboardVisible()<<std::endl;
        VR_Shutdown();
        return 0;
    }
    bool gridOnly=mode=="--grid";
    bool rgb=mode=="--rgb-test";
    bool scene=mode=="--scene" || mode=="--scene-test" || gridOnly;
    bool test=mode=="--grid-test" || mode=="--test" || mode=="--scene-test" || rgb;
    if(argc>2 || (!mode.empty() && !scene && !test)) {
        std::cout<<"vr-mirror [--grid-test | --test | --scene | --scene-test | --grid | --rgb-test]\n";
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Runtime runtime(scene);
    if(!VRCompositor() || !VROverlay()) throw std::runtime_error("SteamVR compositor or overlay unavailable");
    char name[256]{};
    runtime.sys->GetStringTrackedDeviceProperty(0,Prop_ModelNumber_String,name,sizeof name);
    auto l=runtime.sys->GetEyeToHeadTransform(Eye_Left);
    auto r=runtime.sys->GetEyeToHeadTransform(Eye_Right);
    float dist=0;
    for(int i=0;i<3;++i) {float d=r.m[i][3]-l.m[i][3];dist+=d*d;}
    std::cout<<"HMD="<<name<<" eye distance(mm)="<<1000*std::sqrt(dist)
             <<" IPD property(mm)="<<1000*runtime.sys->GetFloatTrackedDeviceProperty(0,Prop_UserIpdMeters_Float)<<std::endl;
    Display display;
    display.start(test||gridOnly);
    TestScene grid;
    if(scene) grid.start(display.dev.Get());
    Eye eyes[2];
    Marker marker;
    Marker flagged;
    flagged.protectedFlag=true;
    int magenta[3][2]{},background[3][2]{};
    auto start=GetTickCount64();
    unsigned step=0,frames=0;
    std::string sequence[2];
    ULONGLONG sampleAt=0;
    while(IsWindow(display.window)) {
        MSG m{};
        while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
            if(m.message==WM_KEYDOWN && m.wParam==VK_ESCAPE) return 0;
            if(m.message==WM_KEYDOWN && m.wParam=='M' && !(m.lParam&(1<<30))) {
                marker.show(!marker.shown);
                std::cout<<"Marker "<<(marker.shown?"ON":"OFF")<<std::endl;
            }
            TranslateMessage(&m); DispatchMessageW(&m);
        }
        VREvent_t event{};
        while(runtime.sys->PollNextEvent(&event,sizeof event)) {
            if(event.eventType==VREvent_Quit){runtime.sys->AcknowledgeQuit_Exiting();return test?3:0;}
        }
        if(!IsWindow(display.window)) break;
        if(scene) grid.draw();
        auto elapsed=GetTickCount64()-start;
        if(gridOnly) {
            if(elapsed>26000) return 0;
            continue;
        }
        if(elapsed<1000){if(!scene) Sleep(10);continue;}
        if(!eyes[0].srv) {
            for(int i=0;i<2;++i) eyes[i].acquire(EVREye(i),display.dev.Get());
        }
        display.draw(eyes);
        ++frames;
        if(rgb && elapsed>=sampleAt) {
            display.measure(nullptr,nullptr,sequence);
            sampleAt=elapsed+150;
            if(elapsed>9600) {
                std::cout<<"RGB left="<<sequence[0]<<" right="<<sequence[1]<<std::endl;
                return sequence[0].find("RGB")!=std::string::npos &&
                       sequence[1].find("RGB")!=std::string::npos ? 0 : 6;
            }
        }
        if(test && !rgb && step==3 && elapsed>=9000) {
            int purple[2]{},gridPoints[2]{};
            display.measure(purple,gridPoints);
            std::cout<<"ProtectedContent magenta(L,R)="<<purple[0]<<","<<purple[1]
                     <<" grid(L,R)="<<gridPoints[0]<<","<<gridPoints[1]<<std::endl;
            break;
        }
        if(test && !rgb && step<3 && elapsed>=3000+2000*step) {
            display.measure(magenta[step],background[step]);
            std::cout<<"marker="<<(marker.shown?"on":"off")<<" magenta(L,R)="<<magenta[step][0]<<","<<magenta[step][1]
                     <<" grid(L,R)="<<background[step][0]<<","<<background[step][1]
                     <<" renderer="<<VRCompositor()->GetLastFrameRenderer()<<" frames="<<frames<<std::endl;
            if(++step==3) {
                if(mode=="--scene-test") flagged.show(true);
                else break;
            }
            marker.show(step==1);
        }
        if(!test) {
            auto hr=display.swap->Present(scene?0:1,0);
            check(hr);
            if(hr==DXGI_STATUS_OCCLUDED && !scene) Sleep(100);
        }
        else display.ctx->Flush();
        if(!scene) Sleep(test?25:5);
    }
    if(test) {
        if(step!=3) return 3;
        bool detected=true;
        for(int i=0;i<2;++i) {
            if((scene || mode=="--grid-test") && std::min(background[0][i],background[2][i])<1000) {
                std::cerr<<"Missing stereo test grid\n"; return 4;
            }
            detected &= magenta[1][i]>std::max(magenta[0][i],magenta[2][i])+100;
        }
        std::cout<<(detected?"Marker detected in both eyes":"Marker not confirmed in both eyes")<<std::endl;
        if(!detected) return 5;
    }
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}



