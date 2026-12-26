// OpenVR test driver for an isolated, synthetic HMD. Never registered or
// installed by the viewer. Head motion starts on the verifier's signal.
#include <windows.h>
#include <openvr_driver.h>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <chrono>
#include <thread>
#include <mutex>
#include <d3d11.h>
#include <wrl/client.h>
#include <fstream>
#include <map>
#include <atomic>
#include "sweep-ruler.h"
#include "test-panel.h"
#include "isolated-runtime.h"

namespace {
using namespace vr;
using namespace std::chrono;
using Time=steady_clock;
using Microsoft::WRL::ComPtr;
constexpr int fps=90;
// Use a private virtual vsync independent of desktop refresh and visibility.
class Display final : public IVRVirtualDisplay {
    HANDLE timer{};
    Time::time_point epoch=Time::now();
    uint64_t frames=0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    struct Buffer {
        ComPtr<ID3D11Texture2D> image;
        ComPtr<IDXGIKeyedMutex> mutex;
    };
    std::map<uint64_t,Buffer> shared;
    std::filesystem::path report;
    std::atomic<double> start{};
    test::Ruler ruler;
    test::Panel panel;
    bool done=false;

    double ticks() const {return duration<double>(Time::now()-epoch).count()*fps;}
public:
    EVRInitError open() {
        wchar_t root[1024]{};
        auto len=GetEnvironmentVariableW(L"VR_OVERLAY_TEST_ROOT",root,1024);
        if(!len || len>=1024) return VRInitError_Driver_Failed;
        report=std::filesystem::path(root)/L"optical.log";
        auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
                                  D3D11_SDK_VERSION,&device,nullptr,&ctx);
        if(FAILED(hr) || !ruler.init(device.Get()) || !panel.init(device.Get(),true)) return VRInitError_Driver_Failed;
        timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        return timer?VRInitError_None:VRInitError_Driver_Failed;
    }
    void arm() {start=ticks();}
    void close() {
        if(timer) CloseHandle(timer);
        timer=nullptr;
        shared.clear();
        panel.close();
        ruler={};
        ctx.Reset();
        device.Reset();
        start=0;frames=0;
        done=false;
    }
    void Present(const PresentInfo_t* frame,uint32_t size) override {
        if(!frame || !device || size<sizeof(SharedTextureHandle_t)) return;
        const auto handle=frame->backbufferTextureHandle;
        if(!shared.count(handle)) {
            Buffer buffer;
            if(FAILED(device->OpenSharedResource(reinterpret_cast<HANDLE>(handle),IID_PPV_ARGS(&buffer.image)))) return;
            D3D11_TEXTURE2D_DESC desc{};
            buffer.image->GetDesc(&desc);
            if(desc.Width!=2*test::Ruler::side || desc.Height!=test::Ruler::side ||
               desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM || FAILED(buffer.image.As(&buffer.mutex))) return;
            if(shared.size()>=8) shared.clear();
            shared.emplace(handle,std::move(buffer));
        }
        auto& buffer=shared.at(handle);
        const auto began=start.load();
        const bool active=began && !done;
        if(active) ruler.poll(ctx.Get());
        if(buffer.mutex->AcquireSync(0,0)!=S_OK) return;
        const auto elapsed=int((ticks()-began)*1000/fps);
        if(!began) panel.present(ctx.Get(),buffer.image.Get());
        if(active) {
            ++frames;
            ruler.submit(ctx.Get(),buffer.image.Get(),elapsed);
        }
        buffer.mutex->ReleaseSync(0);
        if(active && elapsed>=10000) {
            done=true;
            std::ofstream out(report);
            out<<"Sweep presents="<<frames<<'\n';
            if(ruler.verify(out) && frames>=850 && frames<=920) out<<"Optical pass\n";
        }
    }
    void WaitForPresent() override {
        const double now=ticks();
        const auto seconds=(std::floor(now)+1-now)/fps;
        LARGE_INTEGER delay{};
        delay.QuadPart=-std::max(1LL,LONGLONG(seconds*10000000));
        if(SetWaitableTimer(timer,&delay,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,25);
    }
    bool GetTimeSinceLastVsync(float* seconds,uint64_t* counter) override {
        if(!seconds || !counter) return false;
        const auto t=ticks();
        *counter=uint64_t(t);
        *seconds=float((t-std::floor(t))/fps);
        return true;
    }
};
class Headset final: public ITrackedDeviceServerDriver, public IVRDisplayComponent {
    HANDLE begin{};
    HANDLE resolution{};
    ULONGLONG scaleAt{};
    static constexpr unsigned percentages[]={100,80,100,90,80,90,100};
    std::atomic<unsigned> scaleIndex{};
    Display display;
    HANDLE timer{};
    std::jthread sensor;
    std::mutex poseMutex;
    Time::time_point start{};
    bool moving=false,offAxis=false;
    static void wave(double t,double length,double frequency,double amplitude,double& position,double& speed) {
        // Ease out of and back into rest over a quarter cycle. No synthetic
        // impulse in the HMD velocity when the frequency changes.
        const double omega=6.283185307179586*frequency;
        const double s=std::sin(omega*t),c=std::cos(omega*t);
        const bool ease=std::min(t,length-t)*frequency<.25;
        position=amplitude*s*(ease?std::abs(s):1);
        speed=amplitude*omega*c*(ease?2*std::abs(s):1);
    }
public:
    uint32_t id=k_unTrackedDeviceIndexInvalid;
    EVRInitError Activate(uint32_t index) override {
        if(display.open()) return VRInitError_Driver_Failed;
        wchar_t session[33]{};
        if(GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_SESSION",session,33)!=32)
            return VRInitError_Driver_Failed;
        begin=CreateEventW(nullptr,TRUE,FALSE,(std::wstring(L"Local\\OverlaySync-Sweep-")+session).c_str());
        if(!begin) return VRInitError_Driver_Failed;
        if(GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_DYNAMIC",nullptr,0)) {
            resolution=CreateEventW(nullptr,TRUE,FALSE,(std::wstring(L"Local\\OverlaySync-Resolution-")+session).c_str());
            if(!resolution) return VRInitError_Driver_Failed;
        }
        offAxis=GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_OFF_AXIS",nullptr,0)!=0;
        auto props=VRProperties();
        auto handle=props->TrackedDeviceToPropertyContainer(index);
        props->SetStringProperty(handle,Prop_ModelNumber_String,"OverlaySync Test HMD");
        props->SetStringProperty(handle,Prop_SerialNumber_String,"OverlaySync-Null-Sweep");
        props->SetStringProperty(handle,Prop_ManufacturerName_String,"OverlaySync");
        props->SetFloatProperty(handle,Prop_UserIpdMeters_Float,offAxis?.069f:.064f);
        props->SetFloatProperty(handle,Prop_UserHeadToEyeDepthMeters_Float,0);
        props->SetFloatProperty(handle,Prop_DisplayFrequency_Float,float(fps));
        props->SetFloatProperty(handle,Prop_SecondsFromVsyncToPhotons_Float,1.f/fps);
        props->SetUint64Property(handle,Prop_CurrentUniverseId_Uint64,1234);
        props->SetBoolProperty(handle,Prop_IsOnDesktop_Bool,false);
        props->SetBoolProperty(handle,Prop_DisplayDebugMode_Bool,false);
        props->SetBoolProperty(handle,Prop_WillDriftInYaw_Bool,false);
        props->SetBoolProperty(handle,Prop_HasDisplayComponent_Bool,true);
        id=index;
        // The sensor runs independently of the server message loop.
        timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        if(!timer) return VRInitError_Driver_Failed;
        sensor=std::jthread([this](std::stop_token stop){
            LARGE_INTEGER delay{};
            delay.QuadPart=-20000;
            while(!stop.stop_requested()) {
                if(!SetWaitableTimer(timer,&delay,0,nullptr,nullptr,FALSE)) break;
                auto pose=GetPose();
                VRServerDriverHost()->TrackedDevicePoseUpdated(id,pose,sizeof(pose));
                if(WaitForSingleObject(timer,20)==WAIT_FAILED) break;
            }
        });
        return VRInitError_None;
    }
    void Deactivate() override {
        if(sensor.joinable()) {sensor.request_stop();sensor.join();}
        if(timer) CloseHandle(timer);
        timer=nullptr;
        std::lock_guard lock(poseMutex);
        moving=false;
        display.close();
        id=k_unTrackedDeviceIndexInvalid;
        if(begin) CloseHandle(begin);
        begin=nullptr;
        if(resolution) CloseHandle(resolution);
        resolution=nullptr;
        scaleAt=scaleIndex=0;
    }
    void updateResolution() {
        if(!resolution || scaleIndex+1>=std::size(percentages)) return;
        const auto now=GetTickCount64();
        if(!scaleAt) {
            if(WaitForSingleObject(resolution,0)!=WAIT_OBJECT_0) return;
            scaleAt=now+1100;
        }
        if(now<scaleAt) return;
        ++scaleIndex;
        uint32_t w,h;
        GetRecommendedRenderTargetSize(&w,&h);
        VRServerDriverHost()->SetRecommendedRenderTargetSize(id,w,h);
        scaleAt+=1550;
    }
    void EnterStandby() override {}
    void* GetComponent(const char* name) override {
        if(!_stricmp(name,IVRVirtualDisplay_Version)) return static_cast<IVRVirtualDisplay*>(&display);
        return _stricmp(name,IVRDisplayComponent_Version)==0?static_cast<IVRDisplayComponent*>(this):nullptr;
    }
    void DebugRequest(const char*,char* answer,uint32_t length) override {if(length) *answer=0;}
    DriverPose_t GetPose() override {
        std::lock_guard lock(poseMutex);
        DriverPose_t p{};
        p.poseIsValid=p.deviceIsConnected=true;
        p.result=TrackingResult_Running_OK;
        p.qWorldFromDriverRotation.w=p.qDriverFromHeadRotation.w=p.qRotation.w=1;
        if(!moving && begin && WaitForSingleObject(begin,0)==WAIT_OBJECT_0) {
            start=Time::now();
            display.arm();
            moving=true;
        }
        if(moving) {
            double t=duration<double>(Time::now()-start).count();
            if(t<10.) {
                // A smooth turn, a fast oscillation, then look away and back.
                double yaw{},pitch{},roll{},dy{},dp{},dr{};
                if(t<3) wave(t,3,2./3,.4,yaw,dy);
                else if(t<7) wave(t-3,4,1.5,.38,yaw,dy);
                else wave(t-7,3,1./3,1.16,yaw,dy);
                wave(t,10,.6,.18,pitch,dp);
                wave(t,10,.4,.10,roll,dr);
                // Yaw, then pitch about the turned X axis, then roll
                // about the local Z axis. Report angular rates in world
                // space so predicted poses see the same continuous path.
                const double cy=std::cos(yaw/2),sy=std::sin(yaw/2);
                const double cp=std::cos(pitch/2),sp=std::sin(pitch/2);
                const double cr=std::cos(roll/2),sr=std::sin(roll/2);
                p.qRotation={cy*cp*cr+sy*sp*sr, cy*sp*cr+sy*cp*sr,
                             sy*cp*cr-cy*sp*sr, cy*cp*sr-sy*sp*cr};
                p.vecAngularVelocity[0]=std::cos(yaw)*dp+std::sin(yaw)*std::cos(pitch)*dr;
                p.vecAngularVelocity[1]=dy-std::sin(pitch)*dr;
                p.vecAngularVelocity[2]=-std::sin(yaw)*dp+std::cos(yaw)*std::cos(pitch)*dr;
                wave(t,10,.5,.12,p.vecPosition[0],p.vecVelocity[0]);
                wave(t,10,.7,.04,p.vecPosition[1],p.vecVelocity[1]);
                wave(t,10,.3,.07,p.vecPosition[2],p.vecVelocity[2]);
            }
        }
        return p;
    }
    void GetWindowBounds(int32_t* x,int32_t* y,uint32_t* w,uint32_t* h) override {
        *x=*y=0;*w=3072;*h=1536;
    }
    bool IsDisplayOnDesktop() override {return true;}
    bool IsDisplayRealDisplay() override {return false;}
    void GetRecommendedRenderTargetSize(uint32_t* w,uint32_t* h) override {
        *w=*h=1024;
        wchar_t size[32]{};
        const auto n=GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_RECOMMENDED",size,32);
        unsigned width{},height{};
        if(n && n<32 && swscanf_s(size,L"%ux%u",&width,&height)==2 &&
           width>=512 && width<=4096 && height>=512 && height<=4096) {
            const auto percent=percentages[scaleIndex.load()];
            *w=4*((width*percent+200)/400);
            *h=4*((height*percent+200)/400);
        }
    }
    void GetEyeOutputViewport(EVREye e,uint32_t* x,uint32_t* y,uint32_t* w,uint32_t* h) override {
        *x=e==Eye_Left?0:1536;*y=0;*w=1536;*h=1536;
    }
    void GetProjectionRaw(EVREye eye,float* l,float* r,float* b,float* t) override {
        *l=*b=-1;*r=*t=1;
        if(offAxis) {
            *l=eye==Eye_Left?-1.14f:-.93f;
            *r=eye==Eye_Left?.93f:1.14f;
            *b=-1.09f;
            *t=.98f;
        }
    }
    DistortionCoordinates_t ComputeDistortion(EVREye,float u,float v) override {return {{u,v},{u,v},{u,v}};}
    bool ComputeInverseDistortion(HmdVector2_t*,EVREye,uint32_t,float,float) override {return false;}
};
class Provider final:public IServerTrackedDeviceProvider {
    Headset hmd;
public:
    EVRInitError Init(IVRDriverContext* context) override {
        if(!test::isolatedRuntime(L"vrserver.exe")) return VRInitError_Driver_Failed;
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        return VRServerDriverHost()->TrackedDeviceAdded("OverlaySync-Null-Sweep",TrackedDeviceClass_HMD,&hmd)?
            VRInitError_None:VRInitError_Driver_Failed;
    }
    void Cleanup() override { hmd.Deactivate(); VR_CLEANUP_SERVER_DRIVER_CONTEXT(); }
    const char* const* GetInterfaceVersions() override { return k_InterfaceVersions; }
    void RunFrame() override {hmd.updateResolution();}
    bool ShouldBlockStandbyMode() override {return false;}
    void EnterStandby() override {}
    void LeaveStandby() override {}
} provider;
}
extern "C" __declspec(dllexport) void* HmdDriverFactory(const char* name,int* result) {
    if(!std::strcmp(name,vr::IServerTrackedDeviceProvider_Version)) return &provider;
    if(result) *result=vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
