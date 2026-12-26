#include "tracking.h"
#include "vr-image.h"
#include "scene-feed.h"
#include "scene-bounds.h"
#include <future>
#include <cstring>
#include <chrono>
#include <iostream>
#include <span>
#include <sstream>
#include <string_view>
#include <utility>

namespace anchor {
namespace {
double nowMs() {
    using namespace std::chrono;
    return duration<double,std::milli>(steady_clock::now().time_since_epoch()).count();
}
struct Gray {
    int w{},h{};
    std::span<const uint8_t> pixels;
    Tags read(const std::string& lockedUrl,int& centerOnly,std::optional<Region> crop={}) const {
        if(pixels.empty()) return {};
        return decodeDimmed(pixels.data(),w,h,w,lockedUrl,crop,&centerOnly);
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
    double receivedMs{};
    uint64_t generation{};
    std::string lockedUrl;
    bool probe=false,dimmed=false,checkEdges=false;
    std::optional<Pose> board;
    bool cornersOnly=false,identical=false;
    bool stable=true;
};
struct Reading {
    Stereo cameras;
    Transform head;
    Observations obs;
    int centerOnly[2]{-1,-1};
    ULONGLONG time{};
    double receivedMs{};
    uint64_t generation{};
    bool probe=false,found=false,stable=true;
    explicit Reading(const Frame& frame)
      : cameras(frame.cameras),head(frame.head),time(frame.time),receivedMs(frame.receivedMs),
        generation(frame.generation),probe(frame.probe),stable(frame.stable) {}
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
        return GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_SESSION",id,33)==32 &&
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
    Reading out(in);
    if(in.probe) {
        out.found=in.views[0].detect(in.dimmed);
        return out;
    }
    for(int i=0;i<2;++i) {
        auto& view=in.views[i];
        auto& tags=out.obs[i];
        if(view.pixels.empty()) continue;
        if(in.cornersOnly) {
            if(in.board)
                tags=readCorners(view.pixels.data(),view.w,in.cameras[i],in.head,*in.board,in.lockedUrl);
            // A moved board can be outside all four predicted regions.
            if(tags.empty()) tags=scanCorners(view.pixels.data(),view.w,view.h,view.w,in.lockedUrl);
        } else {
            const auto crop=in.board ?
                boardRegion(in.cameras[i],in.head,*in.board) : std::nullopt;
            tags=view.read(in.lockedUrl,out.centerOnly[i],crop);
        }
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

// Direct-mode drivers can present the eyes without ever drawing the
// scene in vrcompositor. Asking SteamVR to render both eyes makes those
// pre-composition submissions available to the add-on again. The returned
// views are opaque lifetime tokens here. Never sample them or open a window.
class SceneRendering {
    scene_feed::RenderDemand demand;
    void* views[2]{};

    void release() noexcept {
        if(!views[0]) return;
        auto compositor=vr::VRCompositor();
        for(auto& view:views) {
            if(view && compositor) compositor->ReleaseMirrorTextureD3D11(view);
            view=nullptr;
        }
    }
public:
    SceneRendering()=default;
    SceneRendering(const SceneRendering&)=delete;
    SceneRendering& operator=(const SceneRendering&)=delete;
    ~SceneRendering(){release();}
    void reset() noexcept {
        release();
        demand={};
    }
    bool active() const {return demand.active();}
    void update(ID3D11Device* device,unsigned scene,ULONGLONG now,bool received,bool idle) {
        if(!demand.update(now,received,idle)) {
            release();
            return;
        }
        if(views[0]) return;
        auto compositor=vr::VRCompositor();
        if(!compositor || compositor->GetLastFrameRenderer()!=scene || FAILED(device->GetDeviceRemovedReason())) {
            demand.failed(now);
            return;
        }
        for(int i=0;i<2;++i) {
            void* view{};
            auto error=compositor->GetMirrorTextureD3D11(vr::EVREye(i),device,&view);
            if(error!=vr::VRCompositorError_None || !view) {
                release();
                demand.failed(now);
                std::wcout<<L"Source: stereo render request failed eye="<<i<<L" error="<<error<<std::endl;
                return;
            }
            views[i]=view;
        }
        if(!idle) std::wcout<<L"Source: requested SteamVR stereo rendering"<<std::endl;
    }
};
}

struct AnchorTracker::Impl {
    vr::VROverlayHandle_t handle;
    double fallbackWidth;
    ViewerSettings settings;
    double lastTrackedMs{};
    bool unstableFrame=false;
    Quad split[2],edgeScan;
    Surface edges;
    scene_feed::Bounds allocated,extent,region,pending,recommended;
    bool recheck=false;
    ULONGLONG nextEdges{};
    scene_feed::Reader feed;
    SceneRendering rendering;
    ULONGLONG since{GetTickCount64()},lastRaw{},settleUntil{},lastPoseAt{},nextSceneCheck{};
    ULONGLONG lastInvalidPose{},nextInputLog{};
    ULONGLONG lastReport{};
    Transform lastPose{};
    bool sceneAllowed=false,connected=false,holding=false;
    Surface gray[2];
    int w{},h{};
    // One copy/decode in flight. Join the future before destroying storage.
    std::vector<uint8_t> readback[2];
    std::future<Reading> worker;
    std::optional<Frame> copying;
    std::optional<Observations> previousTags;
    CornerHistory history;
    BoardVisibility visibility;
    BoardMotion movement;
    BoardStability stability;
    std::optional<Pose> forecast;
    double frameMs{},previousReadMs{},intervalMs{},decodeMs{};
    std::optional<Pose> candidate,lock;
    ULONGLONG lastClockPoll{},fastUntil{};
    int decoded{},measured{},predicted{},reused{};
    ULONGLONG candidateAt{},lastGood{},nextCapture{},nextLog{},lockedAt{},searchStarted{};
    uint64_t generation{};
    unsigned scenePID{},scans{};
    PlaybackClock clock;
    int locks=0,lastCount[2]{};
    std::string lockedUrl,candidateUrl;
    bool dirty=false,visible=false;

    Impl(ID3D11Device* dev,vr::VROverlayHandle_t overlay,const ViewerSettings& options,double width)
      : handle(overlay),fallbackWidth(width),settings(options) {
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
        previousTags.reset();
        previousReadMs=intervalMs=0;
        fastUntil=0;
        movement={};
        stability={};
        if(forecast) {forecast.reset();dirty=true;}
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
        rendering.reset();
        feed.cancel();
        nextEdges=0;
        pending={};
        copying.reset();
        if(lock) std::wcout<<L"Anchor hidden"<<std::endl;
        lock.reset();
        visibility={};
        clearMeasurements();
        visible=dirty=holding=false;
        since=GetTickCount64();
        nextInputLog=since+2000;
        lastInvalidPose=0;
        searchStarted=since;
        lastTrackedMs=0;
        clock={};
        lockedUrl.clear();
        lastGood=nextCapture=nextLog=lockedAt=lastRaw=0;
        lastPoseAt=settleUntil=lastClockPoll=0;
        lastCount[0]=lastCount[1]=0;
    }
    void configure(const ViewerSettings& options,double width) {
        const bool resizeBoard=width!=fallbackWidth;
        const bool changeMotion=settings.fixedAnchor!=options.fixedAnchor ||
                                settings.predictMotion!=options.predictMotion;
        settings=options;
        fallbackWidth=width;
        if(resizeBoard) reset();
        else {
            if(changeMotion) clearMeasurements();
            fastUntil=0;
            nextCapture=0;
        }
    }
    bool idle() const {
        return !sceneAllowed || (!lock && !candidate && settings.idleDue(GetTickCount64(),searchStarted));
    }
    double trackingDelay(ULONGLONG now) const {
        // Time deliberately spent between captures is not a missed marker.
        // Only count the gap spanned by images that actually reached us.
        return settings.trackingDelay(!settings.fixedAnchor && now<fastUntil,
                                      unstableFrame || lastRaw>visibility.lastSeen+300);
    }
    const wchar_t* waiting() const {
        const auto now=GetTickCount64();
        if(!sceneAllowed) return L"SteamVR で VRChat の起動を待っています";
        if(!feed.attached() && now>since+2000)
            return L"SteamVR 入力が未接続です。アドオンを確認して SteamVR を再起動してください";
        if(feed.failed) return L"SteamVR と同じ GPU で起動してください。共有画像を開けません";
        if(!lastRaw && now>since+2000) {
            if(scene_feed::recent(now,lastInvalidPose,scene_feed::timeout))
                return L"映像を受信中です。HMD のトラッキングを確認してください";
            if(scene_feed::recent(now,feed.lastStale,scene_feed::timeout))
                return L"合成前の映像が遅れています。GPU の負荷を確認してください";
            return L"アドオン接続済み。SteamVR から左右の映像が届きません";
        }
        if(lastRaw && recheck) return L"解像度が変わりました。スクリーン全体を正面から見てください";
        return lastRaw?L"QR アンカーを探しています":L"SteamVR の合成前映像を待っています";
    }
    void capture(ID3D11DeviceContext* ctx,ULONGLONG now) {
        Frame frame;
        frame.generation=generation;
        frame.probe=idle();
        // Do not move the board based on an eye pair from a previous
        // application, or on the head position at the end of decoding.
        const auto draw=[&](ID3D11ShaderResourceView* pair,ULONGLONG stamp,ULONGLONG acquiredAt) {
            now=acquiredAt;
            frame.receivedMs=nowMs();
            auto pose=capturePose();
            if(!pose) {
                lastInvalidPose=now;
                return;
            }
            checkResolution(now);
            if(now>=nextEdges) {
                frame.checkEdges=true;
                nextEdges=now+1000;
                const auto hz=vr::VRSystem()->GetFloatTrackedDeviceProperty(
                    vr::k_unTrackedDeviceIndex_Hmd,vr::Prop_DisplayFrequency_Float);
                frameMs=hz>0 && std::isfinite(hz) ? 1000./hz : 0;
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
        const auto stale=feed.lastStale;
        const bool received=feed.read(now,since,draw);
        // Missing head tracking, stale images and failures to open the
        // shared texture are not evidence that SteamVR skipped rendering.
        if(!connected || feed.failed || feed.lastStale!=stale) rendering.reset();
        else rendering.update(feed.device.Get(),scenePID,now,received,frame.probe);
        if(!received || !frame.time) {
            // Poll the pending request on the next UI tick. Do not feed
            // stale frames to visibility, geometry or playback estimation.
            nextCapture=now;
            return;
        }
        if(holding) {
            std::wcout<<L"Source: scene input resumed gap_ms="<<now-lastRaw<<std::endl;
            holding=false;
        } else if(!lastRaw) std::wcout<<L"Source: pre-composition GPU stereo"<<std::endl;
        lastInvalidPose=0;
        lastRaw=now;
        if(visible) {
            if(!recheck && frame.stable) frame.board=lock;
            // Clock cadence is independent of the much cheaper corner scans.
            if(!recheck && !clock.pollDue(now,lastClockPoll,settings.clockMs,settings.seekClockMs))
                frame.cornersOnly=true;
            else lastClockPoll=now;
            // Reuse only observations of this exact stereo image. A clock
            // scan must still run if the previous pass read only corners.
            frame.identical=frame.board && previousTags && now<=lastGood+100 &&
                (frame.cornersOnly || previousTags->front().front().second>=0);
            // Give the compositor the next request while this pair is
            // decoded. Only a single shared pair can ever be outstanding.
            lastTrackedMs=frame.receivedMs;
            unstableFrame=!frame.stable;
            nextCapture=now;
            if(!trackingDelay(now)) feed.request(now);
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
            auto copy=[&](void* dst,const void* src,size_t length) {
                if(copying->identical && !std::memcmp(dst,src,length)) return;
                copying->identical=false;
                std::memcpy(dst,src,length);
            };
            if(m.RowPitch==unsigned(image.w)) copy(pixels.data(),m.pData,pixels.size());
            else for(int y=0;y<image.h;++y)
                copy(pixels.data()+y*image.w,static_cast<const uint8_t*>(m.pData)+y*m.RowPitch,image.w);
            ctx->Unmap(gray[i].stage.Get(),0);
            image.pixels=pixels;
        }
        if(copying->identical && previousTags) {
            // Refit with this capture's cameras and head even for a repeat.
            Reading current(*copying);
            current.obs=std::move(*previousTags);
            previousTags.reset();
            copying.reset();
            ++reused;
            accept(current,GetTickCount64());
            return;
        }
        previousTags.reset();
        worker=std::async(std::launch::async,process,std::move(*copying));
        copying.reset();
    }

    void accept(const Reading& reading,ULONGLONG now) {
        if(reading.generation!=generation || now-reading.time>400) return;
        if(reading.probe) {
            if(reading.found) {
                searchStarted=now;
                nextCapture=now;
            }
            return;
        }
        ++decoded;
        const auto& obs=reading.obs;
        if(!reading.stable || obs[0].size()<2 || obs[1].size()<2) movement={};
        for(int e=0;e<2;++e) lastCount[e]=int(obs[e].size());
        const auto& tags=obs[0].empty()?obs[1]:obs[0];
        // A close-up may contain the known center clock but no corners. Use
        // the time only, never the center's apparent size or position.
        const auto center=std::max(reading.centerOnly[0],reading.centerOnly[1]);
        if(lock) visibility.observe(reading.time,lockedUrl,obs,center>=0);
        if(lock && center>=0) {
            for(int t:reading.centerOnly) if(t>=0 && t!=center) return;
            for(const auto& eye:obs) for(const auto& tag:eye)
                if(tag.url!=lockedUrl || (tag.second>=0 && tag.second!=center)) return;
            clock.read(center,reading.time,settings.clockMs);
            if(tags.empty()) {
                if(now>=nextLog) {
                    std::wcout<<L"Anchor center clock t="<<center<<L" markers=0"<<std::endl;
                    nextLog=now+500;
                }
                return;
            }
        }
        if(!reading.stable) {
            stability={};
            if(forecast) {forecast.reset();dirty=true;}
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
            clock.read(second,reading.time,settings.clockMs);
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
        if(auto sample=history.clockSample()) clock.read(sample->second,sample->time,settings.clockMs);
        // A stationary board is rendered by SteamVR in absolute coordinates.
        // No per-head-movement updates, and no smoothing lag on head turns.
        const bool confirmed=lock && fit->stereo &&
            fit->markers>=3 && fit->rms<1.25 && obs[0].size()>=2 && obs[1].size()>=2;
        if(!lock || (!confirmed && !nearby(*lock,fit->pose)) || (visible && fit->markers==1)) {
            if(!candidate || candidateUrl!=fit->url || reading.time-candidateAt>500 ||
               !nearby(*candidate,fit->pose)) {
                candidate=fit->pose; candidateAt=reading.time;
                candidateUrl=fit->url;
                nextCapture=now+settings.confirmMs;
                return;
            }
            if(!lock) {
                lockedUrl=fit->url;
                lockedAt=now;
                visibility.lastSeen=reading.time;
                ++locks;
                std::wcout<<L"Anchor locked #"<<locks<<std::endl;
            }
            if(!lock || fit->markers>1) nextLog=0;
        }
        lastGood=reading.time;
        ++measured;
        candidate.reset();
        candidateUrl.clear();
        const bool reliable=visible && !settings.fixedAnchor && fit->stereo && fit->rms<1.25 &&
                            obs[0].size()>=2 && obs[1].size()>=2;
        std::optional<Pose> next;
        if(reliable) {
            previousTags=obs;
            // The previous scene pair is already on its way to the HMD.
            // Cover compositor handoff and decode time, capped in BoardMotion.
            const auto age=nowMs()-reading.receivedMs;
            const auto dt=reading.receivedMs-previousReadMs;
            previousReadMs=reading.receivedMs;
            decodeMs=age;
            if(dt>3 && dt<40 && now<fastUntil)
                intervalMs=intervalMs>0 ? std::lerp(intervalMs,dt,.2) : dt;
            const double period=frameMs>0?frameMs:intervalMs;
            if(settings.predictMotion && age<40 && period>0)
                next=movement.predict(fit->pose,reading.receivedMs,std::max(period,.5*period+age));
            else movement={};
        } else movement={};
        if(!lock) {
            lock=fit->pose;
            dirty=true;
        } else if(!settings.fixedAnchor) {
            auto placement=stability.select(*lock,fit->pose,next,reading.receivedMs,reading.head);
            if(placement) {
                lock=placement->measured;
                forecast=placement->forecast;
                if(forecast) ++predicted;
                dirty=true;
                if(reliable) {fastUntil=now+settings.boostMs;nextCapture=now;}
            } else if(forecast) {
                forecast.reset();
                dirty=true;
            }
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

    void logInput(ULONGLONG now,const wchar_t* state) {
        auto* signal=feed.channel.signal;
        auto age=[&](ULONGLONG t) {return t && t<=now ? LONG64(now-t) : -1LL;};
        const auto captured=InterlockedCompareExchange64(&signal->captured,0,0);
        std::wcout<<L"Source: "<<state<<L" dashboard="<<vr::VROverlay()->IsDashboardVisible()
                  <<L" connected="<<connected<<L" render_request="<<rendering.active()
                  <<L" revision="<<InterlockedCompareExchange(&signal->revision,0,0)
                  <<L" open="<<feed.version<<L" request_ms="<<age(InterlockedCompareExchange64(&signal->request,0,0))
                  <<L" capture_ms="<<age(captured)<<L" valid_ms="<<age(lastRaw)
                  <<L" invalid_pose_ms="<<age(lastInvalidPose)<<L" stale_ms="<<age(feed.lastStale)<<std::endl;
        nextInputLog=now+5000;
    }
    void reportTransfers(ULONGLONG now) {
        auto* t=feed.channel.transfers;
        if(!t || now<lastReport+2000 ||
           InterlockedCompareExchange(&t->enabled,0,0)!=scene_feed::Transfers::connected) return;
        const auto take=[](LONG& n) { return InterlockedExchange(&n,0); };
        const auto span=lastReport ? now-lastReport : 0;
        lastReport=now;
        const auto batches=take(t->batches),bindings=take(t->bindings),primary=take(t->primary);
        const auto reduced=take(t->reduced),rejected=take(t->rejected),duplicates=take(t->duplicates);
        const auto conflicts=take(t->conflicts),pairs=take(t->pairs),busy=take(t->busy),sent=take(t->sent);
        const auto scansDone=std::exchange(decoded,0),poses=std::exchange(measured,0);
        const auto forecasts=std::exchange(predicted,0),repeats=std::exchange(reused,0);
        // Normal sustained playback shouldn't generate a continuous log.
        if(!span || (now>since+30000 && lastRaw && !holding && sent>0)) return;
        std::wcout<<L"Source: transfer ms="<<span<<L" dashboard="<<vr::VROverlay()->IsDashboardVisible()
                  <<L" batches="<<batches<<L" binds="<<bindings<<L" primary="<<primary
                  <<L" reduced="<<reduced<<L" rejected="<<rejected<<L" duplicates="<<duplicates
                  <<L" conflicts="<<conflicts<<L" pairs="<<pairs<<L" busy="<<busy<<L" sent="<<sent
                  <<L" decoded="<<scansDone<<L" poses="<<poses<<L" predicted="<<forecasts<<L" reused="<<repeats
                  <<L" frame_ms="<<frameMs<<L" interval_ms="<<intervalMs<<L" decode_ms="<<decodeMs<<std::endl;
    }
    void checkInput(ULONGLONG now,bool shown) {
        using scene_feed::InputState;
        // An intentional idle sleep can be longer than the feed timeout.
        if(idle() && scene_feed::recent(now,lastRaw,settings.idleMs+scene_feed::timeout)) return;
        switch(scene_feed::inputState(now,lastRaw,connected,shown && lock,settings.hideMs())) {
        case InputState::waiting:
            if(now>=nextInputLog) logInput(now,L"waiting for stereo");
            break;
        case InputState::live: break;
        case InputState::holding:
            if(!holding) {
                logInput(now,L"scene input interrupted, holding anchor");
                // Discard observations in flight across the gap. Do not
                // cancel the GPU handshake or reuse an old frame as a QR.
                holding=true;
                ++generation;
                copying.reset();
                clearMeasurements();
                nextCapture=nextEdges=lastClockPoll=lastPoseAt=0;
            } else if(now>=nextInputLog) logInput(now,L"holding anchor");
            break;
        case InputState::lost:
            logInput(now,L"scene input lost");
            reset();
            break;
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
        if(connected!=feed.attached()) {
            connected=!connected;
            if(!connected) rendering.reset();
            std::wcout<<(connected?L"Source: add-on connected":L"Source: add-on disconnected")<<std::endl;
        }
        if(!pid) return false;
        if(!sceneAllowed && now>=nextSceneCheck) {
            sceneAllowed=acceptsScene(pid);
            nextSceneCheck=now+1000;
            if(sceneAllowed) std::wcout<<L"Source: active scene accepted"<<std::endl;
        }
        if(!sceneAllowed) return false;
        reportTransfers(now);
        checkInput(now,shown);
        if(lock && visible!=shown) {
            visible=shown;
            ++generation;
            copying.reset();
            clearMeasurements();
            nextCapture=now;
            if(shown) std::wcout<<L"Anchor in standing space"<<std::endl;
        }
        if(worker.valid() && worker.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)
            accept(worker.get(),now);
        if(candidate && now>candidateAt+500) {candidate.reset();candidateUrl.clear();}
        if(lock && (visible ? visibility.expired(now,settings.hideMs()) : now>lastGood+1400)) reset();
        if(!worker.valid()) {
            if(copying) startDecode(ctx);
            // Gate only new captures. GPU readback, decoding, timeouts and
            // overlay placement must keep progressing at the UI tick rate.
            else if(now>=nextCapture && (!visible || nowMs()-lastTrackedMs>=trackingDelay(now))) {
                nextCapture=now+(idle()?settings.idleMs:candidate?settings.confirmMs:
                                 lock?settings.acquireMs:settings.searchMs);
                capture(ctx,now);
            }
        }
        if(forecast && now>lastGood+100) {
            forecast.reset();
            dirty=true;
        }
        if(lock && dirty) {
            auto api=vr::VROverlay();
            auto transform=(forecast?forecast->plane:lock->plane).matrix();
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

AnchorTracker::AnchorTracker(ID3D11Device* dev,vr::VROverlayHandle_t handle,const ViewerSettings& settings,double width)
    : impl(std::make_unique<Impl>(dev,handle,settings,width)) {}
void AnchorTracker::configure(const ViewerSettings& settings,double width){impl->configure(settings,width);}
AnchorTracker::~AnchorTracker()=default;
void AnchorTracker::reset(){impl->reset();}
bool AnchorTracker::hasLocked() const {return impl->locks>0;}
uint64_t AnchorTracker::lastSeen() const {return impl->visibility.lastSeen;}
DWORD AnchorTracker::pollDelay() const {
    const auto now=GetTickCount64();
    if(!impl->sceneAllowed || !impl->connected) return 100;
    const bool pending=impl->copying || impl->worker.valid();
    if(!impl->visible) {
        // Sleep between idle scans, never during the GPU handoff or decode.
        if(pending) return 2;
        if(now>=impl->nextCapture) return 6;
        const auto limit=impl->idle() && !impl->rendering.active() ? 100u : 16u;
        return DWORD(std::min<ULONGLONG>(impl->nextCapture-now,limit));
    }
    if(impl->holding) return 10;
    const auto delay=impl->trackingDelay(now);
    if(!delay) return 1;
    if(pending) return 2;
    return DWORD(std::clamp(delay-(nowMs()-impl->lastTrackedMs),1.,6.));
}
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
    if(!impl->feed.attached()) s<<L"SteamVR 入力待ち";
    else if(!impl->sceneAllowed) s<<L"VRChat 待ち";
    else if(impl->holding) s<<L"HOLD  入力の復帰待ち";
    else if(scene_feed::recent(GetTickCount64(),impl->lastInvalidPose,scene_feed::timeout)) s<<L"HMD の追跡待ち";
    else if(!impl->lastRaw) s<<L"合成前映像待ち";
    else if(impl->recheck) s<<L"解像度の再確認中。スクリーン全体を正面から見てください";
    else if(impl->idle()) s<<L"IDLE";
    else if(impl->visible && (impl->settings.fixedAnchor || GetTickCount64()-impl->lastGood>500)) s<<L"HOLD";
    else s<<(impl->lock?L"LOCK":L"SCAN")<<L"  L"<<impl->lastCount[0]<<L" R"<<impl->lastCount[1];
    if(impl->lock && impl->clock.second>=0) s<<L"   QR "<<impl->clock.second<<L"s";
    return s.str();
}
} // namespace anchor
