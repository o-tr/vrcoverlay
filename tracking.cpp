#include "tracking.h"
#include "vr-image.h"
#include <future>
#include <chrono>
#include <iostream>
#include <span>
#include <sstream>

namespace anchor {
namespace {
struct Gray {
    int w{},h{};
    std::span<const uint8_t> pixels;
    Tags read(const std::string& lockedUrl={},std::optional<Region> region={}) const {
        if(pixels.empty()) return {};
        return decodeDimmed(pixels.data(),w,h,w,lockedUrl,region);
    }
    // One inexpensive attempt. Alternate scans look for a dimmed board.
    bool detect(bool dimmed) const {
        if(pixels.empty()) return false;
        if(!dimmed) return !decode(pixels.data(),w,h,w).empty();
        const auto boosted=boostContrast(pixels.data(),w,h,w);
        return !decode(boosted.data(),w,h,w).empty();
    }
};
struct Frame {
    Stereo cameras;
    Gray views[3]; // SteamVR left, right, app's clean desktop
    Transform head;
    ULONGLONG time{};
    uint64_t generation{};
    double widthHint{};
    std::string lockedUrl;
    bool fromDesktop=false;
    bool probe=false,dimmed=false;
    std::optional<Camera> calibrated;
    std::optional<Pose> expected; // where to look first in the desktop image
};
struct Reading {
    std::optional<Estimate> result;
    std::optional<Calibration> mapping;
    ULONGLONG time{};
    uint64_t generation{};
    int left{},right{},desktop{},desktopSecond=-1;
    std::string desktopUrl;
    bool fromDesktop=false;
    bool resized=false;
    bool probe=false,found=false;
};

Reading process(Frame in) {
    // The game always comes first.
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    Reading out;
    out.time=in.time;
    out.generation=in.generation;
    if(in.probe) {
        out.probe=true;
        out.found=in.views[0].detect(in.dimmed);
        return out;
    }
    auto& view=in.views[2];
    std::optional<Region> region;
    if(in.expected && in.calibrated && in.calibrated->width==view.w && in.calibrated->height==view.h)
        region=boardRegion(*in.calibrated,in.head,*in.expected);
    auto tags=view.read(in.lockedUrl,region);
    out.desktop=int(tags.size());
    if(!tags.empty()) {
        out.desktopUrl=tags.front().url;
        out.desktopSecond=tags.front().second;
    }
    if(in.fromDesktop) {
        out.fromDesktop=true;
        if(!in.calibrated) return out;
        auto& c=*in.calibrated;
        out.resized=c.width!=view.w || c.height!=view.h;
        if(!out.resized)
            out.result=solve({c,Camera{}},{tags,Tags{}},in.widthHint);
    } else {
        Observations obs{in.views[0].read(in.lockedUrl),in.views[1].read(in.lockedUrl)};
        out.left=int(obs[0].size());
        out.right=int(obs[1].size());
        out.result=solve(in.cameras,obs,in.widthHint);
        if(out.left>=3 || out.right>=3) {
            static ULONGLONG report{};
            if(in.time>report+2500) {
                report=in.time;
                for(int i=0;i<3;++i) {
                    auto& c=in.cameras[i%2];
                    std::wcout<<L"Eye "<<i<<L" projection="<<c.left<<L","<<c.right<<L","<<c.top<<L","<<c.bottom<<L" x="<<c.eye.o.x;
                    for(auto& t:(i==2?tags:obs[i])) {
                        std::wcout<<L" QR"<<t.corner;
                        for(auto p:t.pixels) std::wcout<<L" "<<p.x<<L","<<p.y;
                    }
                    std::wcout<<std::endl;
                }
            }
        }
        if(out.result && !tags.empty())
            out.mapping=calibrate(in.cameras,*out.result,tags,view.w,view.h);
    }
    if(out.result) out.result->pose.plane=in.head*out.result->pose.plane;
    return out;
}

bool nearby(const Pose& a,const Pose& b) {
    return norm(a.plane.o-b.plane.o)<a.width*0.11 &&
        std::abs(1.0-b.width/a.width)<0.14 && dot(a.plane.x,b.plane.x)>0.955 &&
        dot(a.plane.z,b.plane.z)>0.955;
}
Pose smooth(const Pose& a,const Pose& b) {
    const double diff=norm(b.plane.o-a.plane.o)/a.width+norm(b.plane.z-a.plane.z)*0.5;
    const double t=std::clamp(diff*52,0.24,0.95);
    auto blend=[t](V3 p,V3 q){return p*(1-t)+q*t;};
    auto o=blend(a.plane.o,b.plane.o);
    auto x=unit(blend(a.plane.x,b.plane.x));
    auto z=unit(cross(x,blend(a.plane.y,b.plane.y)));
    return {{o,x,cross(z,x),z},a.width*(1-t)+b.width*t};
}
}

struct AnchorTracker::Impl {
    vr::VROverlayHandle_t handle;
    double fallbackWidth;
    Mirrors mirrors;
    Quad grayscale;
    Surface gray[3];
    int w[3]{},h[3]{};
    // Only one decode can be in flight. Keep the storage alive until the
    // future has joined, including when the tracker is destroyed mid-scan.
    std::vector<uint8_t> readback[3];
    std::future<Reading> worker;
    std::optional<Frame> copying;
    std::optional<Pose> candidate,lock;
    std::optional<Camera> calibrated;
    ULONGLONG candidateAt{},lastGood{},nextCapture{},nextLog{},lockedAt{};
    uint64_t generation{};
    unsigned scenePID{};
    PlaybackClock clock;
    int locks=0,lastCount[3]{};
    std::string lockedUrl,candidateUrl;
    bool dirty=false,fixed=false,trackingDesktop=false,metadataOnly=false,suspended=false;
    ULONGLONG missingSince{},movingUntil{},activeUntil{};
    unsigned scans{};
    // How long to keep the calibration and position of a board that is hidden
    // by a menu or out of view, and to keep searching at full speed.
    static constexpr ULONGLONG keepLost=30000,searchFast=10000;

    Impl(ID3D11Device* dev,vr::VROverlayHandle_t overlay,double hint)
      : handle(overlay),fallbackWidth(hint) {
        if(!vr::VRCompositor()) throw std::runtime_error("SteamVR compositor unavailable");
        mirrors.acquire(dev);
        grayscale.init(dev,R"(
            Texture2D img:register(t0); SamplerState samp:register(s0);
            float ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
                return dot(img.Sample(samp,uv).rgb,float3(0.299,0.587,0.114));
            })");
        for(int i=0;i<2;++i) {
            const auto& d=mirrors.eyes[i].desc;
            resize(dev,i,d.Width,d.Height);
        }
        activeUntil=GetTickCount64()+searchFast;
        std::wcout<<L"Anchor scanning "<<w[0]<<L"x"<<h[0]
                  <<L" + "<<w[1]<<L"x"<<h[1]<<std::endl;
    }
    void resize(ID3D11Device* dev,int i,int width,int height) {
        const double factor=std::min(1.0,1600.0/std::max(width,height));
        int nw=std::max(1,int(width*factor)),nh=std::max(1,int(height*factor));
        if(w[i]==nw && h[i]==nh) return;
        gray[i]=Surface{};
        gray[i].init(dev,nw,nh,DXGI_FORMAT_R8_UNORM,true);
        w[i]=nw;h[i]=nh;
    }
    void reset() {
        ++generation;
        candidate.reset();
        copying.reset();
        if(lock && !suspended) std::wcout<<L"Anchor hidden"<<std::endl;
        lock.reset();
        calibrated.reset();
        fixed=trackingDesktop=dirty=metadataOnly=suspended=false;
        activeUntil=GetTickCount64()+searchFast;
        clock={};
        lockedUrl.clear();
        candidateUrl.clear();
        lastGood=nextCapture=nextLog=lockedAt=missingSince=movingUntil=0;
        lastCount[0]=lastCount[1]=lastCount[2]=0;
    }

    bool idle() const {
        return !scenePID || (!lock && !candidate && GetTickCount64()>=activeUntil);
    }

    // Queue R8 readback and record the pose at capture, not at decode completion.
    void capture(ID3D11DeviceContext* ctx,ULONGLONG now,const SceneReader& scene) {
        vr::TrackedDevicePose_t head{};
        vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding,0,&head,1);
        if(!head.bPoseIsValid || !head.bDeviceIsConnected) return;
        Frame frame;
        frame.head=Transform::from(head.mDeviceToAbsoluteTracking);
        frame.time=now; frame.generation=generation;
        frame.widthHint=lock?lock->width:fallbackWidth;
        frame.lockedUrl=lock?lockedUrl:candidateUrl;
        auto queue=[&](int i,ID3D11ShaderResourceView* srv){
            frame.views[i].w=w[i]; frame.views[i].h=h[i];
            grayscale.draw(ctx,gray[i].rtv.Get(),srv,w[i],h[i]);
            ctx->CopyResource(gray[i].stage.Get(),gray[i].tex.Get());
        };
        // Never feed the overlay back into the position solver. Once visible,
        // only a calibrated independent desktop image may update the pose.
        ++scans;
        if(idle()) {
            frame.probe=true;
            frame.dimmed=scans%2==0;
            queue(0,mirrors.eyes[0].srv);
        } else if(!trackingDesktop) {
            for(int i=0;i<2;++i) {
                frame.cameras[i]=camera(i,w[i],h[i]);
                queue(i,mirrors.eyes[i].srv);
            }
        } else {
            frame.fromDesktop=true;
            frame.calibrated=calibrated;
            // After a miss, alternate full searches with cropped attempts.
            // The tighter crop can still help recover a dimmed board.
            if(lock && (!missingSince || scans%2==0)) frame.expected=lock;
        }
        if((candidate || lock) && scene) {
            if(auto image=scene(scenePID); image.texture && image.ageMs<650) {
                // Initial stereo timing belongs to the mirror. Only use the
                // desktop timestamp once it is the source of the QR value.
                if(frame.fromDesktop) frame.time-=image.ageMs;
                auto tex=image.texture;
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                ComPtr<ID3D11Device> dev;
                tex->GetDevice(&dev);
                resize(dev.Get(),2,d.Width,d.Height);
                ComPtr<ID3D11ShaderResourceView> srv;
                checked(dev->CreateShaderResourceView(tex,nullptr,&srv));
                queue(2,srv.Get());
            }
        }
        if(trackingDesktop && !frame.views[2].w) return;
        ctx->Flush();
        copying=std::move(frame);
    }

    void startDecode(ID3D11DeviceContext* ctx) {
        for(int i=0;i<3;++i) {
            auto& image=copying->views[i];
            if(!image.w || !image.pixels.empty()) continue;
            auto& pixels=readback[i];
            pixels.resize(size_t(image.w)*image.h);
            D3D11_MAPPED_SUBRESOURCE m{};
            auto hr=ctx->Map(gray[i].stage.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
            if(hr==DXGI_ERROR_WAS_STILL_DRAWING) return;
            checked(hr);
            if(m.RowPitch==unsigned(image.w))
                memcpy(pixels.data(),m.pData,pixels.size());
            else for(int y=0;y<image.h;++y)
                memcpy(pixels.data()+y*image.w,static_cast<const uint8_t*>(m.pData)+y*m.RowPitch,image.w);
            ctx->Unmap(gray[i].stage.Get(),0);
            image.pixels=pixels;
        }
        worker=std::async(std::launch::async,process,std::move(*copying));
        copying.reset();
    }

    void accept(const Reading& reading,ULONGLONG now) {
        if(reading.generation!=generation || now-reading.time>650) return;
        if(reading.probe) {
            lastCount[0]=lastCount[1]=lastCount[2]=0;
            if(reading.found) {
                activeUntil=now+searchFast;
                nextCapture=now;
            }
            return;
        }
        const bool desktopChanged=lastCount[2]!=reading.desktop;
        lastCount[0]=reading.left;
        lastCount[1]=reading.right;
        lastCount[2]=reading.desktop;
        if(reading.fromDesktop && (reading.resized ||
                (reading.desktop>0 && reading.desktopUrl!=lockedUrl))) {
            reset(); // a new board needs its own unobstructed stereo pair
            return;
        }
        if(!reading.result) {
            if(reading.fromDesktop && reading.desktop>=1 && reading.desktopUrl==lockedUrl) {
                // A single marker or an uncalibrated image supplies time only.
                metadataOnly=true;
                clock.read(reading.desktopSecond,reading.time);
                // Time alone does not say where a suspended board is now.
                missingSince=suspended ? reading.time : 0;
                // A previous "Searching" report can suppress periodic logs
                // for 2.5 s. Always report recovery and the change of count.
                if(desktopChanged || now>=nextLog) {
                    std::wcout<<L"Anchor t="<<clock.second<<L" desktop="<<reading.desktop<<L" holding pose"<<std::endl;
                    nextLog=now+800;
                }
                return;
            }
            if(!missingSince) missingSince=reading.time;
            if(now>=nextLog) {
                std::wcout<<L"Searching: QR L="<<reading.left<<L" R="<<reading.right
                          <<L" desktop="<<reading.desktop<<std::endl;
                nextLog=now+2500;
            }
            return;
        }
        auto& fit=*reading.result;
        metadataOnly=false;
        if(lock && lockedUrl!=fit.url) reset();
        if(lock && nearby(*lock,fit.pose)) {
            if(norm(fit.pose.plane.o-lock->plane.o)>0.004*lock->width ||
               dot(fit.pose.plane.z,lock->plane.z)<0.9999) movingUntil=now+700;
            lock=smooth(*lock,fit.pose);
        } else if(candidate && candidateUrl==fit.url && reading.time-candidateAt<700 && nearby(*candidate,fit.pose)) {
            lock=fit.pose;
            lockedUrl=fit.url;
            lockedAt=now;
            ++locks;
            std::wcout<<L"Anchor locked #"<<locks<<std::endl;
            nextLog=0;
        } else {
            candidate=fit.pose; candidateAt=reading.time;
            candidateUrl=fit.url;
            nextCapture=now;
            if(lock && !missingSince) missingSince=now;
            return;
        }
        if(!calibrated && reading.mapping) {
            calibrated=reading.mapping->camera;
            std::wcout<<L"Desktop calibrated "<<calibrated->width<<L"x"<<calibrated->height
                      <<L" rms="<<reading.mapping->rms<<L"px"<<std::endl;
        }
        candidate.reset();
        missingSince=0;
        suspended=false;
        lastGood=reading.time;
        clock.read(fit.second,reading.time);
        dirty=true;
        if(now>=nextLog) {
            auto c=lock->plane.o;
            std::wcout<<L"Anchor t="<<clock.second<<L" QR L="<<reading.left<<L" R="<<reading.right
                <<L" desktop="<<reading.desktop<<L" rms="<<fit.rms<<L"px center="<<c.x<<L","<<c.y<<L","<<c.z
                <<L" board="<<lock->width<<L"m "<<(reading.fromDesktop?L"desktop":fit.stereo?L"stereo":L"prior")<<std::endl;
            nextLog=now+1000;
        }
    }

    bool tick(ID3D11DeviceContext* ctx,bool shown,const SceneReader& scene) {
        auto now=GetTickCount64();
        auto pid=vr::VRCompositor()->GetCurrentSceneFocusProcess();
        if(scenePID!=pid) {reset();scenePID=pid;}
        if(!pid) return false;
        if(shown && lock && !trackingDesktop && !fixed) {
            // Discard stereo work queued just before the first overlay frame.
            ++generation;
            copying.reset();
            nextCapture=nextLog=missingSince=0;
            if(!calibrated && scene) {
                trackingDesktop=true;
                metadataOnly=true;
            }
            else if(calibrated) trackingDesktop=true;
            else {
                fixed=true;
                if(scene) scene(0);
                std::wcout<<L"No matching desktop view. Holding world pose until F5."<<std::endl;
            }
        }
        if(worker.valid() && worker.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)
            accept(worker.get(),now);
        // A sighting that was never confirmed must not keep the fast search going.
        if(candidate && now>candidateAt+2000) candidate.reset();
        // A stream with no new frames (static image or minimized window) is
        // different from fresh frames that actually show the board has gone.
        if(lock && missingSince && now>missingSince+1000 && !(trackingDesktop && !calibrated)) {
            // Hide at once in case the viewer has moved, but resume from the
            // desktop view alone when a menu closes or the viewer looks back.
            if(!trackingDesktop || now>missingSince+keepLost) reset();
            else if(!suspended) {
                suspended=true;
                std::wcout<<L"Anchor hidden"<<std::endl;
            }
        }
        if(!worker.valid() && !fixed) {
            if(copying) startDecode(ctx);
            else if(now>=nextCapture) {
                // A screen that has stayed still for 5 s needs fewer updates. The
                // playback clock stays within 65 ms at this interval.
                const auto desktopInterval=suspended ? 400 : calibrated ?
                    (now<movingUntil?33:now<movingUntil+5000 || now<lockedAt+8000?70:125) : (lastCount[2]?115:250);
                // Nothing is shown for a long time when the URL is not allowed.
                const bool unused=lock && !shown && now>lockedAt+10000;
                nextCapture=now+(idle() ? 1000 : trackingDesktop ? desktopInterval : unused?500:lock?100:130);
                capture(ctx,now,scene);
            }
        }
        if(lock && dirty) {
            auto api=vr::VROverlay();
            auto transform=lock->plane.matrix();
            checked(api->SetOverlayTransformAbsolute(handle,vr::TrackingUniverseStanding,&transform));
            checked(api->SetOverlayWidthInMeters(handle,float(lock->width)));
            dirty=false;
        }
        return lock && !suspended && (calibrated || !scene || fixed || now-lockedAt>=2700);
    }
};

AnchorTracker::AnchorTracker(ID3D11Device* dev,vr::VROverlayHandle_t handle,double hint)
    : impl(std::make_unique<Impl>(dev,handle,hint)) {}
AnchorTracker::~AnchorTracker()=default;
void AnchorTracker::reset(){impl->reset();}
bool AnchorTracker::hasLocked() const {return impl->locks>0;}
bool AnchorTracker::idle() const {return impl->idle();}
const std::string& AnchorTracker::url() const {return impl->lockedUrl;}
PlaybackTarget AnchorTracker::playback() const {return impl->clock.target(GetTickCount64());}
bool AnchorTracker::tick(ID3D11DeviceContext* ctx,bool shown,const SceneReader& scene){return impl->tick(ctx,shown,scene);}
std::wstring AnchorTracker::status() const {
    std::wostringstream s;
    bool hold=impl->fixed||impl->metadataOnly||(impl->trackingDesktop && GetTickCount64()-impl->lastGood>1200);
    s<<L"QR  ";
    if(impl->suspended) s<<L"LOST";
    else if(hold) s<<L"HOLD";
    else if(impl->idle()) s<<L"IDLE";
    else if(impl->trackingDesktop) s<<L"TRACK  "<<impl->lastCount[2];
    else s<<(impl->lock?L"LOCK":L"SCAN")<<L"  L"<<impl->lastCount[0]<<L" R"<<impl->lastCount[1];
    if(impl->lock) s<<L"   QR "<<impl->clock.second<<L"s";
    return s.str();
}
} // namespace anchor
