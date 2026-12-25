#include "tracking.h"
#include "vr-image.h"
#include "scene-feed.h"
#include "scene-bounds.h"
#include <future>
#include <chrono>
#include <iostream>
#include <span>
#include <sstream>
#include <string_view>

namespace anchor {
namespace {
struct Gray {
    int w{},h{};
    std::span<const uint8_t> pixels;
    Tags read(const std::string& lockedUrl,int& centerOnly) const {
        if(pixels.empty()) return {};
        return decodeDimmed(pixels.data(),w,h,w,lockedUrl,{},&centerOnly);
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
    Gray views[2];
    Transform head;
    ULONGLONG time{};
    uint64_t generation{};
    std::string lockedUrl;
    bool probe=false,dimmed=false,checkEdges=false;
    std::optional<Pose> corners;
    bool stable=true;
};
struct Reading {
    Stereo cameras;
    Transform head;
    Observations obs;
    int centerOnly[2]{-1,-1};
    ULONGLONG time{};
    uint64_t generation{};
    bool probe=false,found=false,stable=true;
};

// Use SteamVR's own application metadata. No access to the scene
// process, its window, or any desktop capture is required.
bool acceptsScene(unsigned pid) {
    auto apps=vr::VRApplications();
    char key[vr::k_unMaxApplicationKeyLength]{},path[4096]{};
    if(!pid || !apps || apps->GetApplicationKeyByProcessId(pid,key,sizeof key)) return false;
    if(std::string_view(key)=="steam.app.438100" || !_stricmp(key,"system.generated.vrchat.exe")) return true;
    if(!_stricmp(key,"system.generated.anchor-scene.exe")) {
        wchar_t id[33]{};
        return GetEnvironmentVariableW(L"VRCOVERLAY_TEST_SESSION",id,33)==32 &&
               wcsspn(id,L"0123456789abcdef")==32;
    }
    vr::EVRApplicationError err{};
    apps->GetApplicationPropertyString(key,vr::VRApplicationProperty_BinaryPath_String,path,sizeof path,&err);
    if(err!=vr::VRApplicationError_None) return false;
    const std::string_view full(path);
    auto exe=full.substr(full.find_last_of("/\\")+1);
    return !_stricmp(exe.data(),"VRChat.exe");
}

Reading process(Frame in) {
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    Reading out;
    out.time=in.time;
    out.generation=in.generation;
    out.cameras=in.cameras;
    out.head=in.head;
    if(in.probe) {
        out.probe=true;
        out.found=in.views[0].detect(in.dimmed);
        return out;
    }
    out.stable=in.stable;
    for(int i=0;i<2;++i) {
        auto& view=in.views[i];
        auto& tags=out.obs[i];
        if(in.corners)
            tags=readCorners(view.pixels.data(),view.w,in.cameras[i],in.head,*in.corners,in.lockedUrl);
        // A moved board can be outside all four predicted regions.
        if(tags.empty()) tags=view.read(in.lockedUrl,out.centerOnly[i]);
    }
    return out;
}

bool nearby(const Pose& a,const Pose& b) {
    return norm(a.plane.o-b.plane.o)<a.width*0.11 &&
        std::abs(1.0-b.width/a.width)<0.14 && dot(a.plane.x,b.plane.x)>0.955 &&
        dot(a.plane.z,b.plane.z)>0.955;
}

double speed(const vr::HmdVector3_t& v) {
    return norm({v.v[0],v.v[1],v.v[2]});
}

bool slow(const vr::TrackedDevicePose_t& pose) {
    return speed(pose.vAngularVelocity)<.12 && speed(pose.vVelocity)<.09;
}
bool closePose(const Transform& a,const Transform& b) {
    return norm(a.o-b.o)<.004 && dot(a.z,b.z)>.999992 && dot(a.x,b.x)>.999992;
}
struct SamplePose {
    Transform head;
    bool stable;
};
// Pair a copy with the pose used for rendering, never with the pose when
// barcode decoding finishes. The standing-space live pose is a fallback for
// runtimes without frame timing or with a different origin.
std::optional<SamplePose> capturePose() {
    vr::TrackedDevicePose_t live{};
    vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding,0,&live,1);
    if(!live.bPoseIsValid || !live.bDeviceIsConnected) return {};
    auto current=Transform::from(live.mDeviceToAbsoluteTracking);
    auto compositor=vr::VRCompositor();
    vr::Compositor_FrameTiming timing{};
    timing.m_nSize=sizeof(timing);
    const auto& pose=timing.m_HmdPose;
    if(compositor->GetTrackingSpace()==vr::TrackingUniverseStanding &&
       compositor->GetFrameTiming(&timing) && pose.bPoseIsValid && pose.bDeviceIsConnected) {
        const auto frame=Transform::from(pose.mDeviceToAbsoluteTracking);
        return SamplePose{frame,slow(live) && slow(pose) && closePose(frame,current)};
    }
    return SamplePose{current,slow(live)};
}
}

struct AnchorTracker::Impl {
    vr::VROverlayHandle_t handle;
    double fallbackWidth;
    const bool fixed;
    Quad split[2],edgeScan;
    Surface edges;
    scene_feed::Bounds allocated,extent,region,pending,recommended;
    bool recheck=false;
    ULONGLONG nextEdges{};
    scene_feed::Reader feed;
    ULONGLONG since{GetTickCount64()},lastRaw{},settleUntil{},lastPoseAt{},nextSceneCheck{};
    Transform lastPose{};
    bool sceneAllowed=false,connected=false;
    Surface gray[2];
    int w{},h{};
    // One copy/decode in flight. Join the future before destroying storage.
    std::vector<uint8_t> readback[2];
    std::future<Reading> worker;
    std::optional<Frame> copying;
    CornerHistory history;
    BoardVisibility visibility;
    std::optional<Pose> candidate,lock;
    ULONGLONG nextClock{};
    ULONGLONG candidateAt{},lastGood{},nextCapture{},nextLog{},lockedAt{},activeUntil{};
    uint64_t generation{};
    unsigned scenePID{},scans{};
    PlaybackClock clock;
    int locks=0,lastCount[2]{};
    std::string lockedUrl,candidateUrl;
    bool dirty=false,visible=false;
    static constexpr ULONGLONG searchFast=10000;

    Impl(ID3D11Device* dev,vr::VROverlayHandle_t overlay,double hint,bool fixedAnchor)
      : handle(overlay),fallbackWidth(hint),fixed(fixedAnchor) {
        if(!vr::VRCompositor()) throw std::runtime_error("SteamVR compositor unavailable");
        if(!feed.init(dev)) throw std::runtime_error("SteamVR scene channel unavailable");
        std::wcout<<L"Source: waiting for SteamVR scene input"<<std::endl;
        for(int i=0;i<2;++i) {
            const std::string code=std::string(R"(
            Texture2D img:register(t0); SamplerState samp:register(s0);
            float ps(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
                uv.x=uv.x*.5+)")+(i?"0.5":"0.0")+R"(;
                return dot(img.Sample(samp,uv).rgb,float3(.299,.587,.114));
            })";
            split[i].init(dev,code.c_str());
        }
        // One small GPU pass at startup and after a resolution change.
        // Check periodically for a changed viewport in a reused allocation.
        static_assert(scene_feed::Bounds::lines==32);
        edgeScan.init(dev,R"(
            Texture2D img:register(t0);
            uint ps(float4 pos:SV_POSITION):SV_TARGET {
                uint width,height;
                img.GetDimensions(width,height);
                width/=2;
                const bool vertical=pos.y>=2;
                const int eye=(int(pos.y)&1)*width;
                const int limit=vertical?height:width;
                const int cross=int(pos.x*(vertical?width:height)/32);
                [loop] for(int i=limit-1;i>=0;--i) {
                    int2 p=vertical?int2(cross,i):int2(i,cross);
                    p.x+=eye;
                    if(any(img.Load(int3(p,0)).rgb!=0)) return uint(i+1);
                }
                return 0;
            })");
        edges.init(dev,scene_feed::Bounds::lines,4,DXGI_FORMAT_R32_UINT,true);
    }
    void clearMeasurements() {
        history={};
        visibility={};
        candidate.reset();
        candidateUrl.clear();
    }
    void resize(scene_feed::Bounds size) {
        const auto factor=std::min(1.0,1600.0/std::max(size.width,size.height));
        const int width=std::max(1L,std::lround(size.width*factor));
        const int height=std::max(1L,std::lround(size.height*factor));
        if(w!=width || h!=height) {
            Surface next[2];
            for(auto& surface:next)
                surface.init(feed.device.Get(),width,height,DXGI_FORMAT_R8_UNORM,true);
            for(int i=0;i<2;++i) gray[i]=std::move(next[i]);
            w=width;
            h=height;
        }
        region=size;
        clearMeasurements();
        std::wcout<<L"Source: eye "<<feed.width<<L"x"<<feed.height
                  <<L", view "<<size.width<<L"x"<<size.height
                  <<L", scanning "<<w<<L"x"<<h<<L" at_ms="<<GetTickCount64()<<std::endl;
    }
    // A smaller submission can reuse a larger texture with old pixels in
    // the margins. A SteamVR recommendation alone cannot tell us whether
    // the scene followed it. Hold the anchor until a new stereo fit can.
    void checkResolution(ULONGLONG now) {
        scene_feed::Bounds hint;
        vr::VRSystem()->GetRecommendedRenderTargetSize(&hint.width,&hint.height);
        if(!hint.width || !hint.height) hint=recommended;
        const scene_feed::Bounds size{feed.width,feed.height};
        const bool changed=hint!=recommended && recommended.width && recommended.height;
        recommended=hint;
        if(allocated==size && !changed) return;
        if(allocated!=size) {
            allocated=extent=size;
            resize(extent);
        } else if(region!=extent) resize(extent);
        else clearMeasurements();
        recheck=changed && extent.contains(hint) && hint!=extent;
        if(changed) {
            std::wcout<<L"Source: recommended "<<hint.width<<L"x"<<hint.height
                      <<L" at_ms="<<now<<std::endl;
            settleUntil=now+200;
        }
        pending={};
        nextEdges=0;
    }
    bool confirmResolution(const Reading& reading) {
        if(!recheck) return true;
        const auto choice=scene_feed::calibratedView(extent,recommended,reading.cameras,reading.obs,
                                                     reading.head,lock?&*lock:nullptr);
        if(!choice) return false;
        recheck=false;
        const auto size=*choice;
        std::wcout<<L"Source: confirmed view "<<size.width<<L"x"<<size.height
                  <<L" at_ms="<<GetTickCount64()<<std::endl;
        if(region==size) return true;
        resize(size);
        nextCapture=0;
        return false;
    }
    bool checkBounds(ID3D11DeviceContext* ctx) {
        D3D11_MAPPED_SUBRESOURCE m{};
        auto hr=ctx->Map(edges.stage.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING) return false;
        checked(hr);
        using scene_feed::Bounds;
        Bounds::Edges lines[4];
        for(int i=0;i<4;++i)
            memcpy(lines[i].data(),static_cast<const uint8_t*>(m.pData)+i*m.RowPitch,sizeof(lines[i]));
        ctx->Unmap(edges.stage.Get(),0);
        copying->checkEdges=false;
        const Bounds size{
            Bounds::extent(feed.width,extent.width,lines[0],lines[1]),
            Bounds::extent(feed.height,extent.height,lines[2],lines[3])
        };
        if(size!=extent) {
            // Ignore isolated black transitions. A larger visible area can
            // always disprove an earlier crop immediately.
            if(size==pending || size.width>extent.width || size.height>extent.height) {
                extent=size;
                recheck=false;
                resize(size);
                copying.reset();
                nextCapture=0;
                return false;
            }
            pending=size;
            nextEdges=nextCapture=0;
            copying.reset();
            return false;
        }
        pending={};
        return true;
    }
    void reset() {
        ++generation;
        feed.cancel();
        nextEdges=0;
        pending={};
        copying.reset();
        if(lock) std::wcout<<L"Anchor hidden"<<std::endl;
        lock.reset();
        clearMeasurements();
        visible=dirty=false;
        since=GetTickCount64();
        activeUntil=since+searchFast;
        clock={};
        lockedUrl.clear();
        lastGood=nextCapture=nextLog=lockedAt=lastRaw=0;
        lastPoseAt=settleUntil=nextClock=0;
        lastCount[0]=lastCount[1]=0;
    }
    bool idle() const {
        return !sceneAllowed || (!lock && !candidate && GetTickCount64()>=activeUntil);
    }
    const wchar_t* waiting() const {
        const auto now=GetTickCount64();
        if(!sceneAllowed) return L"SteamVR で VRChat の起動を待っています";
        if(!feed.attached(now) && now>since+2000)
            return L"SteamVR 入力が未接続です。アドオンを確認して SteamVR を再起動してください";
        if(feed.failed) return L"SteamVR と同じ GPU で起動してください。共有画像を開けません";
        if(!lastRaw && now>since+2000) return L"合成前の映像が届きません。SteamVR の描画形式を確認してください";
        if(lastRaw && recheck) return L"解像度が変わりました。スクリーン全体を正面から見てください";
        return lastRaw?L"QR アンカーを探しています":L"SteamVR の合成前映像を待っています";
    }
    void capture(ID3D11DeviceContext* ctx,ULONGLONG now) {
        Frame frame;
        frame.generation=generation;
        frame.probe=idle();
        // Do not move the board based on an eye pair from a previous
        // application, or on the head position at the end of decoding.
        const auto draw=[&](ID3D11ShaderResourceView* pair,ULONGLONG stamp) {
            auto pose=capturePose();
            if(!pose) return;
            checkResolution(now);
            if(now>=nextEdges) {
                frame.checkEdges=true;
                nextEdges=now+1000;
                edgeScan.draw(ctx,edges.rtv.Get(),pair,scene_feed::Bounds::lines,4);
                ctx->CopyResource(edges.stage.Get(),edges.tex.Get());
            }
            frame.time=stamp;
            frame.head=pose->head;
            frame.lockedUrl=lock?lockedUrl:candidateUrl;
            frame.dimmed=(++scans%2==0);
            if(!pose->stable || (lastPoseAt && now-lastPoseAt<250 && !closePose(lastPose,frame.head)))
                settleUntil=std::max(settleUntil,now+100);
            lastPose=frame.head;
            lastPoseAt=now;
            frame.stable=stamp>=settleUntil && now-stamp<=60;
            for(int i=0;i<(frame.probe?1:2);++i) {
                frame.views[i].w=w;
                frame.views[i].h=h;
                frame.cameras[i]=camera(i,w,h);
                split[i].draw(ctx,gray[i].rtv.Get(),pair,w,h,0,0,
                              float(feed.width)/region.width,float(feed.height)/region.height);
                ctx->CopyResource(gray[i].stage.Get(),gray[i].tex.Get());
            }
            ctx->Flush();
        };
        if(!feed.read(now,since,draw) || !frame.time) {
            // Poll the pending request on the next UI tick. Do not feed
            // stale frames to visibility, geometry or playback estimation.
            nextCapture=now;
            return;
        }
        if(!lastRaw) std::wcout<<L"Source: pre-composition GPU stereo"<<std::endl;
        lastRaw=now;
        if(visible) {
            const auto target=clock.target(now);
            const bool nearTick=target.motion==Motion::running &&
                std::abs(target.seconds-std::round(target.seconds))<.12;
            const bool needClock=nearTick || target.motion==Motion::sample;
            if(!recheck && frame.stable && !needClock && now<nextClock) frame.corners=lock;
            else nextClock=now+145;
            nextCapture=now+(needClock?24:48);
        }
        copying=std::move(frame);
    }

    void startDecode(ID3D11DeviceContext* ctx) {
        if(copying->checkEdges && !checkBounds(ctx)) return;
        for(int i=0;i<2;++i) {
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
        if(reading.generation!=generation || now-reading.time>400) return;
        if(reading.probe) {
            if(reading.found) {
                activeUntil=now+searchFast;
                nextCapture=now;
            }
            return;
        }
        const auto& obs=reading.obs;
        for(int e=0;e<2;++e) lastCount[e]=int(obs[e].size());
        const auto& tags=obs[0].empty()?obs[1]:obs[0];
        // A close-up may contain the known center clock but no corners. Use
        // the time only, never the center's apparent size or position.
        const auto center=std::max(reading.centerOnly[0],reading.centerOnly[1]);
        if(lock && center>=0) {
            for(int t:reading.centerOnly) if(t>=0 && t!=center) return;
            for(const auto& eye:obs) for(const auto& tag:eye)
                if(tag.url!=lockedUrl || (tag.second>=0 && tag.second!=center)) return;
            clock.read(center,reading.time);
            if(tags.empty()) {
                visibility={};

                if(now>=nextLog) {
                    std::wcout<<L"Anchor center clock t="<<center<<L" markers=0"<<std::endl;
                    nextLog=now+500;
                }
                return;
            }
        }
        if(!reading.stable) {
            visibility={};

            candidate.reset();
            candidateUrl.clear();
            if(!lock) return;
            // A timestamp is independent of the camera pose. Accept only
            // non-conflicting observations of the already authorized page.
            int second=-1;
            for(const auto& eye:obs) for(const auto& tag:eye) {
                if(tag.url!=lockedUrl) return;
                if(tag.second>=0) {
                    if(second>=0 && second!=tag.second) return;
                    second=tag.second;
                }
            }
            clock.read(second,reading.time);
            return;
        }
        if(lock && visible && visibility.lost(reading.cameras,reading.head,*lock,reading.time,
                                             !tags.empty())) {
            reset();
            return;
        }
        if(!tags.empty() && lock && !tags.front().url.empty() && tags.front().url!=lockedUrl)
            reset();
        if(!confirmResolution(reading)) return;
        auto fit=history.observe(reading.cameras,reading.head,obs,reading.time,lock?&*lock:nullptr,fallbackWidth);
        if(!fit) {
            if(!visible && now>=nextLog) {
                std::wcout<<L"Searching: QR L="<<lastCount[0]<<L" R="<<lastCount[1]<<std::endl;
                nextLog=now+2500;
            }
            return;
        }

        if(fit->url!=lockedUrl && fit->url!=candidateUrl) clock={};
        // The first frame may have supplied the URL and clock, while a
        // later frame supplied the second marker needed for placement.
        if(auto sample=history.clockSample()) clock.read(sample->second,sample->time);
        // A stationary board is rendered by SteamVR in absolute coordinates.
        // No per-head-movement updates, and no smoothing lag on head turns.
        const bool confirmed=lock && fit->stereo &&
            fit->markers>=3 && fit->rms<1.25 && obs[0].size()>=2 && obs[1].size()>=2;
        if(!lock || (!confirmed && !nearby(*lock,fit->pose)) || (visible && fit->markers==1)) {
            if(!candidate || candidateUrl!=fit->url || reading.time-candidateAt>500 ||
               !nearby(*candidate,fit->pose)) {
                candidate=fit->pose; candidateAt=reading.time;
                candidateUrl=fit->url;
                nextCapture=now;
                return;
            }
            if(!lock) {
                lockedUrl=fit->url;
                lockedAt=now;
                ++locks;
                std::wcout<<L"Anchor locked #"<<locks<<std::endl;
            }
            if(!lock || fit->markers>1) nextLog=0;
        }
        lastGood=reading.time;
        candidate.reset();
        candidateUrl.clear();
        if(!lock || (!fixed && (norm(lock->plane.o-fit->pose.plane.o)>.003*lock->width ||
           dot(lock->plane.z,fit->pose.plane.z)<.99998 || dot(lock->plane.x,fit->pose.plane.x)<.99998))) {
            lock=fit->pose;
            dirty=true;
        }
        if(now>=nextLog) {
            const auto c=lock->plane.o;
            std::wcout<<L"Anchor t="<<clock.second<<L" QR L="<<lastCount[0]<<L" R="<<lastCount[1]
                <<L" rms="<<fit->rms<<L"px center="<<c.x<<L","<<c.y<<L","<<c.z
                <<L" board="<<lock->width<<L"m "<<(fit->stereo?L"stereo":L"prior")
                <<L" markers="<<fit->markers<<std::endl;
            nextLog=now+1000;
        }
    }

    bool tick(ID3D11DeviceContext* ctx,bool shown) {
        const auto now=GetTickCount64();
        const auto pid=vr::VRCompositor()->GetCurrentSceneFocusProcess();
        if(scenePID!=pid) {
            reset();
            scenePID=pid;
            sceneAllowed=false;
            nextSceneCheck=0;
        }
        if(connected!=feed.attached(now)) {
            connected=!connected;
            std::wcout<<(connected?L"Source: add-on connected":L"Source: add-on disconnected")<<std::endl;
        }
        if(!pid) return false;
        if(!sceneAllowed && now>=nextSceneCheck) {
            sceneAllowed=acceptsScene(pid);
            nextSceneCheck=now+1000;
            if(sceneAllowed) std::wcout<<L"Source: active scene accepted"<<std::endl;
        }
        if(!sceneAllowed) return false;
        if(lastRaw && now-lastRaw>scene_feed::timeout) {
            std::wcout<<L"Source: scene input lost"<<std::endl;
            reset();
        }
        if(lock && visible!=shown) {
            visible=shown;
            ++generation;
            copying.reset();
            candidate.reset();
            history={};
            visibility={};
            nextCapture=now;
            if(shown) std::wcout<<L"Anchor in standing space"<<std::endl;
        }
        if(worker.valid() && worker.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)
            accept(worker.get(),now);
        if(candidate && now>candidateAt+500) {candidate.reset();candidateUrl.clear();}
        if(lock && !visible && now>lastGood+1400) reset();
        if(!worker.valid()) {
            if(copying) startDecode(ctx);
            else if(now>=nextCapture) {
                nextCapture=now+(idle()?1000:candidate?45:visible?62:lock?65:95);
                capture(ctx,now);
            }
        }
        if(lock && dirty) {
            auto api=vr::VROverlay();
            auto transform=lock->plane.matrix();
            checked(api->SetOverlayTransformAbsolute(handle,vr::TrackingUniverseStanding,&transform));
            checked(api->SetOverlayWidthInMeters(handle,float(lock->width)));
            dirty=false;
        }
        if(!lock) return false;
        if(visible) return true;
        const auto motion=clock.target(now).motion;
        return motion!=Motion::sample || now>=lockedAt+1700;
    }
};

AnchorTracker::AnchorTracker(ID3D11Device* dev,vr::VROverlayHandle_t handle,double hint,bool fixed)
    : impl(std::make_unique<Impl>(dev,handle,hint,fixed)) {}
AnchorTracker::~AnchorTracker()=default;
void AnchorTracker::reset(){impl->reset();}
bool AnchorTracker::hasLocked() const {return impl->locks>0;}
bool AnchorTracker::idle() const {return impl->idle();}
const std::string& AnchorTracker::url() const {return impl->lockedUrl;}
PlaybackTarget AnchorTracker::playback() const {
    auto now=GetTickCount64();
    return impl->clock.target(now,impl->lastRaw && now-impl->lastRaw<250);
}
bool AnchorTracker::tick(ID3D11DeviceContext* ctx,bool shown){return impl->tick(ctx,shown);}
const wchar_t* AnchorTracker::waiting() const {return impl->waiting();}
std::wstring AnchorTracker::status() const {
    std::wostringstream s;
    s<<L"QR  ";
    if(!impl->feed.attached(GetTickCount64())) s<<L"SteamVR 入力待ち";
    else if(!impl->sceneAllowed) s<<L"VRChat 待ち";
    else if(!impl->lastRaw) s<<L"合成前映像待ち";
    else if(impl->recheck) s<<L"解像度の再確認中。スクリーン全体を正面から見てください";
    else if(impl->idle()) s<<L"IDLE";
    else if(impl->visible && (impl->fixed || GetTickCount64()-impl->lastGood>500)) s<<L"HOLD";
    else s<<(impl->lock?L"LOCK":L"SCAN")<<L"  L"<<impl->lastCount[0]<<L" R"<<impl->lastCount[1];
    if(impl->lock && impl->clock.second>=0) s<<L"   QR "<<impl->clock.second<<L"s";
    return s.str();
}
} // namespace anchor
