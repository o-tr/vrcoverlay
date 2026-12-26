#include <windows.h>
#include <shlobj.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <iomanip>
#include <set>
#include <string>
#include <vector>
namespace fs=std::filesystem;
using namespace winrt;
using namespace winrt::Windows::Data::Json;
#include "webplayer.h"
#include "qr-transport.h"
using Microsoft::WRL::Callback;

namespace {
void pump(unsigned ms) {
    auto deadline=GetTickCount64()+ms;
    do {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        auto now=GetTickCount64();
        if(now>=deadline) break;
        MsgWaitForMultipleObjects(0,nullptr,FALSE,DWORD(std::min<ULONGLONG>(deadline-now,30)),QS_ALLINPUT);
    }while(true);
}

std::wstring evaluate(WebPlayer& web,const wchar_t* expr) {
    struct State { HRESULT hr=E_PENDING; std::wstring data; };
    auto state=std::make_shared<State>();
    check_hresult(web.view->ExecuteScript(expr,Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
        [state](HRESULT hr,LPCWSTR data)->HRESULT {
            state->hr=hr;
            if(data) state->data=data;
            return S_OK;
        }).Get()));
    auto deadline=GetTickCount64()+4000;
    while(state->hr==E_PENDING && GetTickCount64()<deadline) pump(10);
    check_hresult(state->hr);
    return state->data;
}

struct State {
    std::wstring page=L"starting";
    int count=0,ready=0,error=0;
    bool paused=true,seeking=false,muted=false,ad=false;
    double at=0,total=0,rate=1,observedMs=0,frames=0;
    double clockAt=-1,clockTotal=-1,clockAge=-1,seekEnd=-1;
    bool usable() const {return page==L"target" && !error && ready>=2 && total>0;}
};
std::wstring expected;
State read(WebPlayer& web,bool print=true) {
    // Only record numeric transport state. Never return document text, source
    // URLs, titles, session IDs, media content or profile/account information.
    auto expression=std::wstring(LR"JS((()=>{
        let target=)JS")+expected+LR"JS(;
        const page=target?'target':'other';
        const videos=[...document.querySelectorAll('video')];
        const v=videos.filter(x=>!x.ended).sort((a,b)=>b.clientWidth*b.clientHeight-a.clientWidth*a.clientHeight)[0];
        const dialog=document.querySelector('[role="alertdialog"]');
        const clock=window.__vrcPlayback?.state?.()?.clock;
        const ad=!!(target && v && window.__vrcPlayback?.adVisible?.());
        return {clock, page,ad,seekEnd:v?.seekable.length?v.seekable.end(v.seekable.length-1):-1,
            count:videos.length,at:v?.currentTime||0,total:Number.isFinite(v?.duration)?v.duration:0,
            ready:v?.readyState||0,error:v?.error?.code||(dialog?99:0),paused:v?.paused??true,rate:v?.playbackRate??1,
            observedMs:performance.now(),frames:v?.getVideoPlaybackQuality?.().totalVideoFrames??0,
            seeking:v?.seeking||false,muted:v?.muted||false,session:!!navigator.mediaSession,
            pip:!!document.pictureInPictureEnabled&&!v?.disablePictureInPicture};
    })())JS";
    auto raw=evaluate(web,expression.c_str());
    JsonObject o{nullptr};
    if(!JsonObject::TryParse(raw,o)) return {};
    State s;
    s.page=o.GetNamedString(L"page");
    s.count=int(o.GetNamedNumber(L"count"));s.ready=int(o.GetNamedNumber(L"ready"));
    s.error=int(o.GetNamedNumber(L"error"));s.paused=o.GetNamedBoolean(L"paused");
    s.seeking=o.GetNamedBoolean(L"seeking");s.muted=o.GetNamedBoolean(L"muted");
    s.at=o.GetNamedNumber(L"at");s.total=o.GetNamedNumber(L"total");s.rate=o.GetNamedNumber(L"rate");
    s.observedMs=o.GetNamedNumber(L"observedMs");s.frames=o.GetNamedNumber(L"frames");
    s.ad=o.GetNamedBoolean(L"ad");s.seekEnd=o.GetNamedNumber(L"seekEnd",-1);
    if(o.HasKey(L"clock") && o.GetNamedValue(L"clock").ValueType()==JsonValueType::Object) {
        auto clock=o.GetNamedObject(L"clock");
        s.clockAt=clock.GetNamedNumber(L"position",-1);
        s.clockTotal=clock.GetNamedNumber(L"duration",-1);
        s.clockAge=clock.GetNamedNumber(L"age",-1);
    }
    if(print) std::wcout<<L"page="<<s.page<<L" videos="<<s.count<<L" ready="<<s.ready<<L" error="<<s.error
        <<L" paused="<<s.paused<<L" seeking="<<s.seeking<<L" muted="<<s.muted<<L" pos="<<s.at
        <<L" duration="<<s.total<<L" mediaSession="<<o.GetNamedBoolean(L"session")
        <<L" PiP="<<o.GetNamedBoolean(L"pip");
    if(print && s.clockAt>=0) std::wcout<<L" pageClock="<<s.clockAt<<L" age="<<s.clockAge;
    if(print) std::wcout<<std::endl;
    return s;
}

// Only return numeric time indicators in the active player's controls.
void inspectProgress(WebPlayer& web) {
    std::wstring script=L"("+expected+LR"JS() && (()=>{
        const ranges=[],times=[];
        for(const e of document.querySelectorAll('[role="slider"],input[type="range"],progress')) {
            const max=Number(e.getAttribute('aria-valuemax')??e.max);
            const now=Number(e.getAttribute('aria-valuenow')??e.value);
            if(max>1 && Number.isFinite(now)) ranges.push([now,max]);
        }
        for(const e of document.querySelectorAll('span,div,time,[role="timer"]')) {
            if(e.childElementCount || !e.getClientRects().length) continue;
            const t=e.textContent.trim();
            if(!/^-?(?:\d{1,2}:)?\d{1,2}:\d{2}$/.test(t)) continue;
            times.push(t.replace('-', '').split(':').reduce((n,s)=>60*n+Number(s),0));
        }
        return [ranges.slice(0,5),times.slice(0,5)]
    })())JS";
    std::wcout<<L"Progress [ranges,times]="<<evaluate(web,script.c_str())<<std::endl;
}

// Observe a naturally playing title. No play, pause, seek, or rate requests,
// even on timeout or a transition to a different media element.
int observePlayback(WebPlayer& web,double length) {
    const auto deadline=GetTickCount64()+240000;
    std::wcout<<L"Read-only observation. Expected duration="<<length<<std::endl;
    int samples=0,stable=0;
    State last;
    while(GetTickCount64()<deadline && samples<330) {
        pump(500);
        if(!IsWindow(web.window)) return 3;
        auto s=read(web,false);
        if(s.page!=L"target") {
            if(samples) return 3;
            continue;
        }
        if(!s.usable() && !samples && !s.error) continue;
        if(samples++%4==0 || s.ad!=last.ad || s.total!=last.total || s.paused!=last.paused || s.error)
            std::wcout<<L"Sample="<<samples<<L" pos="<<s.at<<L" duration="<<s.total
                      <<L" seekEnd="<<s.seekEnd<<L" pageClock="<<s.clockAt<<L" pageDuration="<<s.clockTotal
                      <<L" age="<<s.clockAge<<L" adLabel="<<s.ad<<L" videos="<<s.count<<L" paused="<<s.paused
                      <<L" rate="<<s.rate<<L" error="<<s.error<<std::endl;
        if(s.error) return 6;
        if(samples%4==1 || s.ad!=last.ad) inspectProgress(web);
        bool matches=s.usable() && !s.paused && !s.seeking && !s.ad && std::abs(s.total-length)<=2;
        if(matches && s.at>last.at && s.at-last.at<1.5 && s.total==last.total) ++stable;
        else stable=0;
        if(stable>=40) {
            std::wcout<<L"Observed playback with a matching duration"<<std::endl;
            return 0;
        }
        last=s;
    }
    return 4;
}

using Actions=std::set<std::wstring>;
Actions webActions(WebPlayer& web) {
    auto raw=evaluate(web,LR"JS(window.__vrcPlayback?.state() || null)JS");
    JsonObject o{nullptr};
    if(!JsonObject::TryParse(raw,o)) {
        std::wcout<<L"Web registration observer unavailable"<<std::endl;
        return {};
    }
    Actions actions;
    const std::set<std::wstring> allowed{L"play",L"pause",L"seekto",L"seekforward",L"seekbackward",L"nexttrack",L"previoustrack",L"stop"};
    std::wcout<<L"Web monitoring="<<o.GetNamedBoolean(L"monitoring")<<L" registered=";
    for(auto&& value:o.GetNamedArray(L"seen")) {
        std::wstring name=value.GetString().c_str();
        if(allowed.contains(name)) std::wcout<<name<<L",";
    }
    std::wcout<<L" active=";
    for(auto&& value:o.GetNamedArray(L"active")) {
        std::wstring name=value.GetString().c_str();
        if(allowed.contains(name)) {
            actions.insert(name);
            std::wcout<<name<<L",";
        }
    }
    std::wcout<<std::endl;
    return actions;
}

// Drive the same WebPlayer::sync path as the QR reader, at normal speed.
// Do not treat a working seek callback alone as evidence of a matching title.
int seekTrial(WebPlayer& web,int length) {
    if(!web.direct) return 3;
    web.contentSeconds=length;
    auto matches=[&](const State& s) {
        return s.usable() && !s.ad && std::abs(s.total-length)<=2 && s.rate==1;
    };
    auto deadline=GetTickCount64()+15000;
    bool seen=false,started=false;
    State origin;
    while(GetTickCount64()<deadline) {
        pump(300);
        if(!IsWindow(web.window)) return 3;
        auto s=read(web,false);
        if(s.error) return 6;
        if(s.usable() && s.paused && !started) {evaluate(web,L"window.__vrcPlayback.invoke('play')");started=true;}
        if(!matches(s) || s.paused || s.seeking || s.ready<3) {
            if(!seen && s.usable()) {
                std::wcout<<L"Observing without commands. ad="<<s.ad<<L" duration="<<s.total<<std::endl;
                seen=true;
            }
            origin={};
            continue;
        }
        if(!origin.usable() || std::abs((s.observedMs-origin.observedMs)*.001-(s.at-origin.at))>1)
            origin=s;
        if(s.at-origin.at>=2.5) break;
    }
    if(!origin.usable() || GetTickCount64()>=deadline || length-origin.at<35) return 4;
    auto actions=webActions(web);
    if(!actions.contains(L"seekto") || !actions.contains(L"pause") || !actions.contains(L"play")) return 4;
    using anchor::Motion;
    // Reuse the element and the URL. An ad indicator must inhibit automatic
    // pause as well as seeking, even when the element's duration matches.
    evaluate(web,L"window.showTestAd(true)");
    for(int n=0;n<10;n++) {
        web.sync({38,n%2?Motion::paused:Motion::running});
        pump(270);
        auto s=read(web,false);
        if(!s.ad || s.paused || s.at>origin.at+10 || !web.feedback || web.feedback->state!=L"ad") return 18;
    }
    evaluate(web,L"window.showTestAd(false)");
    web.contentSeconds=length+200;
    web.sync({39,Motion::paused});
    pump(320);
    if(!web.feedback || web.feedback->state!=L"content" || read(web,false).paused) return 19;
    web.contentSeconds=length;
    auto start=GetTickCount64();
    double maxError=0;
    int samples=0;
    State first,last;
    while(GetTickCount64()-start<6600) {
        auto s=read(web,false);
        if(!matches(s)) return 20;
        auto elapsed=double(GetTickCount64()-start)/1000;
        auto goal=origin.at+16+elapsed;
        web.sync({goal,Motion::running});
        if(elapsed>=4.5 && !s.seeking && !s.paused) {
            if(samples==0) first=s;
            ++samples;
            last=s;
            maxError=std::max(maxError,std::abs(s.at-goal));
        }
        pump(255);
    }
    bool advanced=samples>=5 && last.at-first.at>1 && maxError<=1 &&
                  (last.frames==0 || last.frames>first.frames);
    // A paused QR at the original position uses the site's pause and seekto.
    // Keep the same duration and ad checks in place during restoration.
    auto until=GetTickCount64()+5500;
    State tail;
    while(GetTickCount64()<until) {
        tail=read(web,false);
        if(!matches(tail)) return 21;
        if(tail.paused && !tail.seeking && std::abs(tail.at-origin.at)<=1) break;
        web.sync({origin.at,Motion::paused});
        pump(265);
    }
    pump(850);
    tail=read(web,false);
    const bool restored=matches(tail) && tail.paused && !tail.seeking && std::abs(tail.at-origin.at)<=1;
    const bool normal=evaluate(web,L"window.rateEvents") == L"0";
    std::wcout<<L"Seek-only advancing="<<advanced<<L" samples="<<samples<<L" max_abs_drift="<<maxError
              <<L" duration="<<origin.total<<L" rate="<<tail.rate<<L" restored="<<restored
              <<L" resume_delta="<<tail.at-origin.at<<L" error="<<tail.error<<std::endl;
    return advanced && restored && normal?0:22;
}

// Compare a real browser's video clock with a separate, advancing reference.
// The local test page simulates an early landing on both seek requests.
int driftTrial(WebPlayer& web) {
    web.releaseSync();
    if(evaluate(web,L"window.startDriftTest()")!=L"true") return 11;
    pump(300);
    auto before=read(web);
    if(!before.usable() || !before.muted || !before.paused || std::abs(before.at-34.281706)>.01) return 12;
    auto start=GetTickCount64();
    evaluate(web,L"window.__vrcPlayback.invoke('play')");
    // Two one-second boundaries from the headset, followed by loss of
    // the center QR. The target keeps advancing during a delayed seek.
    anchor::PlaybackClock clock;
    clock.read(37,start-1040);
    clock.read(38,start-960);
    clock.read(38,start-40);
    auto advance=[&] {
        const auto now=GetTickCount64();
        if(now>=start+40 && clock.second==38) clock.read(39,start+40);
        if(now>=start+2040 && clock.second==39) clock.read(41,start+2040);
        web.sync(clock.target(now));
        pump(50);
    };
    auto next=start;
    int consecutive=0;
    ULONGLONG within=0;
    double drift=0;
    while(GetTickCount64()-start<22500 && consecutive<5) {
        advance();
        auto now=GetTickCount64();
        if(now<next) continue;
        auto s=read(web,false);
        auto ms=(now+GetTickCount64())/2-start;
        next=now+230;
        if(!s.usable() || s.paused || s.rate!=1) return 13;
        drift=s.at-(39+double(ms)/1000);
        if(s.seeking || std::abs(drift)>1) within=0;
        else if(!within) within=ms;
        if(!s.seeking && std::abs(drift)<=1) ++consecutive;
        else consecutive=0;
        std::wcout<<L"Drift ms="<<ms<<L" player="<<s.at<<L" error="<<drift<<L" rate="<<s.rate<<std::endl;
    }
    auto calls=evaluate(web,L"window.driftSeeks");
    std::wcout<<L"Follow-up seeks_total="<<calls<<L" within_1s_after_ms="<<within
              <<L" final_drift="<<drift<<L" elapsed_ms="<<GetTickCount64()-start<<std::endl;
    if(calls!=L"2" || consecutive<5 || !within) return 14;
    // A subsecond difference and a missing QR must leave transport alone.
    if(!web.muteForMissingQr(true)) return 15;
    Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
    check_hresult(web.view.As(&audio));
    BOOL muted{};
    check_hresult(audio->get_IsMuted(&muted));
    if(!muted) return 16;
    web.sync({});
    auto at=read(web,false).at;
    pump(1100);
    auto after=read(web,false);
    if(after.rate!=1 || after.at-at<.8 || !web.muteForMissingQr(false)) return 17;
    check_hresult(audio->get_IsMuted(&muted));
    if(muted || evaluate(web,L"window.driftSeeks")!=L"2") return 18;
    std::wcout<<L"Verified delayed seek, normal speed, WebView mute and uninterrupted playback"<<std::endl;
    return 0;
}

// Exercise the real WebPlayer code on a muted offline fixture. Withhold new QR
// values until the page registers its action handler to emulate pose HOLD.
int syncTrial(WebPlayer& web,const fs::path& base) {
    localTest::prepare(web,base);
    expected=L"location.origin==='https://qr.overlaysync.test' && location.pathname==='/index.html'";
    web.start(localTest::page);
    if(!web.direct) return 3;
    auto poll=[&](int qr,int timeout,double goal) {
        auto begin=GetTickCount64();
        do {
            web.sync({double(qr)});
            pump(150);
            auto s=read(web,false);
            if(s.error) return false;
            if(s.usable() && !s.seeking && std::abs(s.at-goal)<1.2) {
                std::wcout<<L"Verified QR="<<qr<<L" actual="<<s.at
                          <<L" elapsed_ms="<<(GetTickCount64()-begin)<<std::endl;
                return true;
            }
        } while(GetTickCount64()-begin<ULONGLONG(timeout));
        read(web);
        return false;
    };
    if(!poll(24,9000,24)) return 4;
    // A last known QR left on screen must not force the player back to 24
    // every five seconds. Feed no new clock sample while the video plays.
    auto end=GetTickCount64()+6100;
    while(GetTickCount64()<end) {web.sync({24});pump(100);}
    auto coast=read(web);
    if(!coast.usable() || coast.seeking || coast.at<29.5) return 10;
    // Pause so the exact one-second boundary is deterministic.
    evaluate(web,L"window.__vrcPlayback.invoke('pause')");
    pump(150);
    auto before=read(web);
    if(!before.usable() || !before.paused) return 5;
    auto boundary=evaluate(web,L"window.__vrcPlayback.align(document.querySelector('video').currentTime+1)[0]");
    if(boundary!=L"\"aligned\"") return 6;
    web.sync({});
    pump(200);
    if(std::abs(read(web,false).at-before.at)>.01) return 7;
    if(!poll(50,2500,50) || !poll(7,2500,7)) return 8;
    // Exercise a delayed player that accepts a request without moving.
    auto coalesced=evaluate(web,LR"JS((()=>{
        navigator.mediaSession.setActionHandler("seekto",()=>{});
        const api=window.__vrcPlayback;
        return [api.align(40)[0],api.align(41)[0],api.align(15)[0]];
    })())JS");
    if(coalesced!=L"[\"called\",\"cooldown\",\"called\"]") return 9;
    std::wcout<<L"Local QR timing, tolerance, target loss, forward and backward seeks passed"<<std::endl;
    return driftTrial(web);
}

// Exercise the real WebView event order and controls with an offline site.
// All navigations stay on the reserved .test host in the demo profile.
int loginTrial(const fs::path& base,bool separateDocument) {
    WebPlayer web;
    localTest::prepare(web,base);
    ShowWindow(web.window,SW_HIDE);
    static constexpr LoginService service{L"Test","https://qr.overlaysync.test/",
                                           L"https://qr.overlaysync.test/login"};
    web.watchNavigation(std::make_shared<PlaybackNavigation>(localTest::page,&service));
    web.installPlayback(WebPlayer::pageCondition(localTest::page),web.navigation->site);
    if(web.beforeCapture(0)!=PlaybackNotice::loading || web.beforeCapture(10000)!=PlaybackNotice::none) return 30;
    check_hresult(web.view->Navigate(localTest::page));
    auto until=[&](auto ready) {
        const auto deadline=GetTickCount64()+6000;
        do {
            pump(30);
            web.updateInteraction(nullptr);
            if(ready()) return true;
        } while(GetTickCount64()<deadline);
        return false;
    };
    auto loaded=[&] {
        return evaluate(web,L"location.pathname==='/index.html' && document.readyState==='complete' && !!window.__vrcPlayback")==L"true";
    };
    if(!until([&]{return loaded() && web.beforeCapture(0)==PlaybackNotice::none;}) ||
       !web.hidden || web.needsInteraction()) return 31;
    // The fixture is only a minute long. Its registered action must still
    // receive a far-away request without clipping to the local duration.
    if(evaluate(web,LR"JS((()=>{
        navigator.mediaSession.setActionHandler("seekto",e=>window.received=e.seekTime);
        window.__vrcPlayback.align(7592.078);
        return window.received===7592.078;
    })())JS")!=L"true") return 32;
    evaluate(web,L"history.pushState({},'', '/login')");
    if(!until([&]{return web.needsInteraction() && !web.hidden;})) return 33;
    web.sync({100});
    if(web.feedback || web.beforeCapture(60000)!=PlaybackNotice::signIn) return 34;
    if(separateDocument) {
        // A second document simulates a challenge that later switches to
        // the player route without reloading. No observer runs on it.
        check_hresult(web.view->Navigate(L"https://qr.overlaysync.test/showcase.html"));
        if(!until([&]{return evaluate(web,
           L"location.pathname==='/showcase.html' && document.readyState==='complete' && !window.__vrcPlayback")==L"true";}))
            return 38;
        evaluate(web,L"history.replaceState({},'', '/index.html')");
        if(!until([&]{return !web.needsInteraction() && web.hidden && loaded();})) return 39;
        std::wcout<<L"Verified media observer restored after a separate challenge document"<<std::endl;
        return 0;
    }
    evaluate(web,L"history.replaceState({},'', '/browse')");
    if(!until([&]{return !web.needsInteraction() && web.hidden && loaded() &&
                         web.beforeCapture(0)==PlaybackNotice::none;})) return 35;
    web.toggle(nullptr);
    evaluate(web,L"history.pushState({},'', '/login')");
    if(!until([&]{return web.needsInteraction();})) return 36;
    evaluate(web,L"history.replaceState({},'', '/index.html?from=login')");
    if(!until([&]{return !web.needsInteraction();}) || web.hidden ||
       evaluate(web,L"location.search==='?from=login'")!=L"true") return 37;
    std::wcout<<L"Verified distant seek, automatic login controls, original QR return and manual F2"<<std::endl;
    return 0;
}

// An in-page dialog does not cause a WebView navigation event. Reproduce
// the first-play sequence on the offline page without a real survey.
int surveyTrial(const fs::path& base) {
    WebPlayer web;
    localTest::prepare(web,base);
    ShowWindow(web.window,SW_HIDE);
    web.watchNavigation(std::make_shared<PlaybackNavigation>(localTest::page));
    web.installPlayback(WebPlayer::pageCondition(localTest::page),PlaybackSite::abema);
    check_hresult(web.view->Navigate(localTest::page));
    const auto deadline=GetTickCount64()+6000;
    while(!web.navigation->atPlayer() && GetTickCount64()<deadline) pump(40);
    if(!web.navigation->atPlayer() || !web.startup) return 51;
    if(evaluate(web,LR"JS((()=>{
        navigator.mediaSession.setActionHandler('play',null);
        document.body.innerHTML=
          '<div class="com-video-EpisodeTitleBlock"><div class="com-shared-viewing_type-ViewingTypeLabel__text--free">無料</div></div>'+
          '<div class="c-vod-EpisodePlayerContainer__play-button-overlay"><button class="com-tv-PlayActionButton">視聴する</button></div>';
        window.presses=0;
        document.querySelector('button').onclick=()=>{
            ++presses;
            const prompt=document.createElement('div');
            prompt.className='com-onboarding-OnboardingModalDemographicSurvey__body';
            prompt.textContent='Test';
            document.body.append(prompt);
        };
        return !!window.__vrcPlayback;
    })())JS")!=L"true") return 52;
    auto tick=[&] {pump(40);web.updateInteraction(nullptr);web.sync({});};
    for(int i=0;i<60 && web.hidden;++i) tick();
    if(!web.needsInteraction() || web.hidden) return 53;
    web.sync({100});
    if(web.feedback || web.beforeCapture(60000)!=PlaybackNotice::survey) return 54;
    for(int i=0;i<18;++i) tick();
    if(!web.needsInteraction() || web.hidden || evaluate(web,L"presses")!=L"1") return 55;
    evaluate(web,L"document.querySelector('.com-onboarding-OnboardingModalDemographicSurvey__body').remove()");
    for(int i=0;i<50 && !web.hidden;++i) tick();
    if(web.needsInteraction() || !web.hidden || !web.startup || evaluate(web,L"presses")!=L"1") return 56;
    // The player can be attached well after the survey has gone away.
    for(int i=0;i<16;++i) tick();
    if(evaluate(web,L"presses")!=L"1") return 57;
    evaluate(web,LR"JS((()=>{
        document.body.innerHTML='<div class="c-vod-EpisodePlayerContainer-screen"><div class="com-vod-VODScreen__player"></div></div>';
        player.className="com-a-Video__video-element";
        player.style.cssText="width:75vw;height:75vh";
        document.querySelector('.com-vod-VODScreen__player').append(player);
    })())JS");
    for(int i=0;i<100 && web.startup;++i) tick();
    if(web.startup || !web.originalView || web.needsInteraction() || !web.hidden) return 58;
    std::wcout<<L"Verified one free play request, interactive survey and automatic fullscreen return"<<std::endl;
    return 0;
}

// A change in scrollbar width can move the episode after the first zoom.
// Verify the actual WebView viewport, including its offset inside the host.
int abemaFullscreenTrial(const fs::path& base) {
    WebPlayer web;
    localTest::prepare(web,base);
    ShowWindow(web.window,SW_HIDE);
    Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
    check_hresult(web.view.As(&audio));
    check_hresult(audio->put_IsMuted(TRUE));
    web.watchNavigation(std::make_shared<PlaybackNavigation>(localTest::page));
    web.installPlayback(WebPlayer::pageCondition(localTest::page),PlaybackSite::abema);
    check_hresult(web.view->Navigate(localTest::page));
    const auto deadline=GetTickCount64()+6000;
    while(!web.navigation->atPlayer() && GetTickCount64()<deadline) pump(40);
    if(!web.navigation->atPlayer() || !web.startup) return 66;
    RECT initial{},bounds{};
    double zoom{},initialZoom{};
    check_hresult(web.controller->get_Bounds(&initial));
    check_hresult(web.controller->get_ZoomFactor(&initialZoom));
    auto restored=[&] {
        check_hresult(web.controller->get_Bounds(&bounds));
        check_hresult(web.controller->get_ZoomFactor(&zoom));
        return EqualRect(&initial,&bounds) && std::abs(initialZoom-zoom)<.001;
    };
    evaluate(web,LR"JS((()=>{
        document.body.className="c-vod-EpisodePlayerContainer-screen";
        const panel=document.createElement("div");
        panel.className="com-vod-VODScreen__player";
        document.body.append(panel);
        panel.append(player);
        player.className="com-a-Video__video-element";
        player.style.cssText="position:absolute;left:5vw;top:12vh;width:75vw;height:75vh";
    })())JS");
    auto tick=[&] {web.sync({});pump(40);};
    for(int i=0;i<100 && restored();++i) tick();
    if(restored() || !web.startup) return 67;
    evaluate(web,L"player.style.cssText='position:absolute;left:15vw;top:10vh;width:62.5vw;height:62.5vh'");
    for(int i=0;i<100 && web.startup;++i) tick();
    if(web.startup || restored() || std::abs(zoom/initialZoom-1.6)>.01) return 68;
    const double w=bounds.right-bounds.left,h=bounds.bottom-bounds.top;
    if(std::abs(bounds.left+.15*w)>2 || std::abs(bounds.top+.10*h)>2 ||
       std::abs(.625*w-initial.right)>2 || std::abs(.625*h-initial.bottom)>2) return 69;
    web.toggle(nullptr);
    if(!restored()) return 70;
    web.toggle(nullptr);
    for(int i=0;i<20;++i) tick();
    if(!restored() || web.startup) return 71;
    // A high-DPI layout can put the bottom of the episode outside the
    // original viewport. Do not leave the next page partially out of view.
    const auto revision=web.navigation->playerRevision();
    if(web.fitEpisode({0,0,.25,.25},revision) || web.fitEpisode({0,0,.8,.5},revision) ||
       !web.fitEpisode({.125,.375,.75,.75},revision) || restored() ||
       bounds.bottom!=initial.bottom || std::abs(bounds.top+initial.bottom*.5)>1) return 72;
    web.navigation->changed(L"https://qr.overlaysync.test/showcase.html",GetTickCount64());
    tick();
    if(!restored()) return 73;
    std::wcout<<L"Verified ABEMA fit, layout correction, F2 and navigation at high DPI"<<std::endl;
    return 0;
}

// Exercise the real host polling loop against an offline player. The first
// request is ignored, then the player drops fullscreen as the preroll ends.
int fullscreenTrial(const fs::path& base) {
    WebPlayer web;
    localTest::prepare(web,base);
    ShowWindow(web.window,SW_HIDE);
    Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
    check_hresult(web.view.As(&audio));
    check_hresult(audio->put_IsMuted(TRUE));
    web.watchNavigation(std::make_shared<PlaybackNavigation>(localTest::page));
    web.installPlayback(WebPlayer::pageCondition(localTest::page),PlaybackSite::nico);
    check_hresult(web.view->Navigate(localTest::page));
    const auto deadline=GetTickCount64()+6000;
    while(!web.navigation->atPlayer() && GetTickCount64()<deadline) pump(40);
    if(!web.navigation->atPlayer() || !web.startup) return 61;
    if(evaluate(web,LR"JS((()=>{
        const panel=document.body;
        panel.className="PlayerPresenter";
        player.dataset.name="video-content";
        player.style.cssText="width:100%;height:100%";
        const ad=document.createElement("span"), button=document.createElement("button");
        ad.textContent="広告";
        button.style.position=ad.style.position="absolute";
        button.style.top=ad.style.top="0";
        panel.append(ad,button);
        window.presses=0;
        window.setFull=full=>{
            button.ariaLabel=full?"全画面表示を終了":"全画面表示する";
            panel.style.cssText=full?"width:100vw;height:100vh":"width:60vw;height:60vh";
        };
        setFull(false);
        button.onclick=()=>{if(++presses>1) setFull(true)};
        return !!window.__vrcPlayback;
    })())JS")!=L"true") return 62;
    auto tick=[&] {web.sync({});pump(40);};
    for(int i=0;i<120 && evaluate(web,L"presses")!=L"2";++i) tick();
    for(int i=0;i<35;++i) tick();
    if(!web.startup || evaluate(web,L"presses===2 && document.body.clientWidth===innerWidth")!=L"true") return 63;
    evaluate(web,L"document.querySelector('span').remove();setFull(false)");
    for(int i=0;i<130 && web.startup;++i) tick();
    if(web.startup || evaluate(web,L"presses===3 && document.body.clientWidth===innerWidth")!=L"true") return 64;
    evaluate(web,L"setFull(false)");
    for(int i=0;i<60;++i) tick();
    if(evaluate(web,L"presses===3 && document.body.clientWidth<innerWidth")!=L"true") return 65;
    std::wcout<<L"Verified browser fullscreen through preroll, missed click and manual exit"<<std::endl;
    return 0;
}

// Emulate the site's mute shortcut in the offline WebView. The probe leaves
// the WebView itself muted and never sends keys to the foreground window.
int shortcutTrial(const fs::path& base) {
    WebPlayer web;
    localTest::prepare(web,base);
    Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
    check_hresult(web.view.As(&audio));
    check_hresult(audio->put_IsMuted(TRUE));
    web.watchNavigation(std::make_shared<PlaybackNavigation>(localTest::page));
    web.installPlayback(WebPlayer::pageCondition(localTest::page),PlaybackSite::prime);
    check_hresult(web.view->Navigate(localTest::page));
    const auto deadline=GetTickCount64()+6000;
    while(!web.navigation->atPlayer() && GetTickCount64()<deadline) pump(40);
    if(!web.navigation->atPlayer()) return 40;
    evaluate(web,L"document.body.id='dv-web-player';player.className='atvwebplayersdk-video-surface'");
    while(GetTickCount64()<deadline) {
        pump(50);
        if(web.navigation->atPlayer() && evaluate(web,
            L"window.__vrcPlayback?.preparePlayer()")==L"\"unmute\"") break;
    }
    if(GetTickCount64()>=deadline || !web.startup) return 41;
    evaluate(web,LR"JS((()=>{
        window.keys=[0,0];
        for(const [index,name] of ['keydown','keyup'].entries()) {
            window.addEventListener(name,e=>{
                if(e.isTrusted && e.code==='KeyM' && e.key==='m' && !e.repeat) {
                    ++keys[index];
                    if(index===0) player.muted=!player.muted;
                }
            });
        }
    })())JS");
    auto run=[&] {
        if(!web.startup) web.startup=std::make_shared<WebPlayer::Startup>(PlaybackSite::prime);
        for(int i=0;i<25 && web.startup;++i) {web.sync({});pump(40);}
        pump(100);
        return !web.startup;
    };
    if(!run() || evaluate(web,L"[...keys,player.muted]")!=L"[1,1,false]") return 42;
    if(!run() || evaluate(web,L"[...keys,player.muted]")!=L"[1,1,false]") return 43;
    evaluate(web,L"player.muted=true");
    for(int i=0;i<15;++i) {web.sync({});pump(40);}
    if(evaluate(web,L"[...keys,player.muted]")!=L"[1,1,true]") return 44;
    web.hidden=false;
    if(!run() || evaluate(web,L"[...keys,player.muted]")!=L"[1,1,true]") return 45;
    std::wcout<<L"Verified a single WebView M key pair, unmuted playback, manual mute and F2"<<std::endl;
    return 0;
}

enum class Mode { Inspect, Web, Sync, Login, Shortcut, Fullscreen };
int trial(WebPlayer& web,const Actions& actions,State before,bool live,double returnTo) {
    constexpr double toleranceSeconds=5.0;
    auto available=[&](std::wstring_view action){
        return actions.contains(std::wstring(action));
    };
    auto send=[&](const std::wstring& name,double value=0.0) {
        if(!available(name) || !read(web,false).usable()) return false;
        std::wcout<<L"Web "<<name<<L" "<<value<<L" ";
        auto js=L"("+expected+L") && window.__vrcPlayback?.invoke('"+name+L"',"+std::to_wstring(value)+L")";
        const bool dispatched=evaluate(web,js.c_str())==L"\"called\"";
        std::wcout<<L"dispatched="<<dispatched<<std::endl;
        return dispatched;
    };
    auto wait=[&](auto test,int ms=5000) {
        auto until=GetTickCount64()+ms;
        do {
            pump(130);
            auto s=read(web,false);
            if(s.error || s.page!=L"target" || (s.usable() && !s.seeking && test(s))) break;
        } while(GetTickCount64()<until);
        return read(web);
    };
    bool pair=available(L"pause") && available(L"play");
    bool absolute=available(L"seekto");
    bool relative=available(L"seekforward") && available(L"seekbackward");
    bool good=true,seekVerified=false;
    if(!pair && !absolute && !relative) {
        std::wcout<<L"No matched playback or seek actions"<<std::endl;
        return 4;
    }
    if(live && returnTo>=before.total) return 2;
    if(live && (!absolute || before.paused || !pair || before.total<65)) {
        std::wcout<<L"Live test requires playing media and absolute seek, play and pause controls"<<std::endl;
        return 4;
    }
    if(pair && !before.paused && !live) {
        good=send(L"pause") && wait([](State s){return s.paused;}).paused;
    }
    if(pair) pump(180);
    auto origin=read(web);
    if(!origin.usable()) return 6;
    double goal=std::round(origin.at)+17;
    if(goal>=origin.total-5) goal=std::round(origin.at)-17;
    auto seek=[&](const std::wstring& action,double requested,double destination) {
        auto initial=read(web,false);
        auto start=GetTickCount64();
        if(!send(action,requested)) return false;
        auto atDestination=[&](State s) {
            double advance=s.paused?0:double(GetTickCount64()-start)/1000;
            double moved=s.at-initial.at;
            bool direction=(destination-initial.at)*moved>0 && std::abs(moved)>3.0;
            return direction && s.at>=destination-toleranceSeconds && s.at<=destination+advance+toleranceSeconds;
        };
        auto hit=wait(atDestination,4500);
        auto elapsed=GetTickCount64()-start;
        pump(1000);
        auto after=read(web);
        bool ok=hit.usable() && after.usable() && !after.seeking && atDestination(hit) && atDestination(after);
        std::wcout<<L"Seek verified="<<ok<<L" target="<<destination<<L" actual="<<hit.at<<L" delta="<<(hit.at-destination)<<L" after_ms="<<elapsed<<std::endl;
        return ok;
    };
    if(live) {
        auto destination=std::round(origin.at)+(origin.at+42<origin.total?30:-30);
        auto start=GetTickCount64();
        bool moved=seek(L"seekto",destination,destination);
        auto first=read(web,false);
        pump(4000);
        auto last=read(web);
        auto dt=double(GetTickCount64()-start)/1000;
        auto lag=last.at-(destination+dt);
        bool progressing=first.usable() && last.usable() && !last.paused && !last.seeking && last.at>first.at+3;
        good=moved && progressing && std::abs(lag)<=toleranceSeconds;
        std::wcout<<L"Live seek advancing="<<progressing<<L" elapsed="<<dt<<L" drift="<<lag<<std::endl;
        if(!last.usable() || !send(L"pause") || !wait([](State s){return s.paused;}).paused) return 6;
        pump(200);
        auto restore=returnTo>=0?returnTo:std::round(origin.at);
        auto restored=seek(L"seekto",restore,restore);
        return good && restored ? 0 : 6;
    }
    if(absolute && goal>=0 && origin.total>30) {
        auto outbound=seek(L"seekto",goal,goal);
        if(relative && read(web,false).usable() && goal>=12 && goal<origin.total-12) {
            auto pos=read(web,false).at;
            auto forward=seek(L"seekforward",10,pos+10);
            auto after=read(web,false);
            if(after.usable() && after.at>pos+4) {
                auto backward=seek(L"seekbackward",10,after.at-10);
                std::wcout<<L"Relative moves verified="<<(forward && backward)<<std::endl;
                good &= forward && backward;
            } else good=false;
        }
        double restore=std::round(before.at);
        auto back=seek(L"seekto",restore,restore);
        seekVerified=outbound && back;
        good &= seekVerified;
    } else if(relative && origin.total>30) {
        double offset=(origin.at+15<origin.total)?10:-10;
        auto outbound=seek(offset>0?L"seekforward":L"seekbackward",10,origin.at+offset);
        bool back=false;
        if(outbound) {
            auto dest=read(web,false).at-offset;
            back=seek(offset>0?L"seekbackward":L"seekforward",10,dest);
        }
        good &= (seekVerified=outbound && back);
    }
    if(pair) {
        bool sent=send(L"play");
        auto motion=wait([](State s){return !s.paused;});
        pump(1000);
        auto later=read(web);
        bool advancing=sent && later.usable() && !later.paused && later.at-motion.at>0.25;
        std::wcout<<L"Resumed="<<advancing<<std::endl;
        good &= advancing;
        if(!later.paused) {
            bool paused=send(L"pause") && wait([](State s){return s.paused;}).paused;
            good &= paused;
        }
    }
    std::wcout<<L"Control verification="<<good<<L" seek="<<seekVerified<<std::endl;
    return !good ? 6 : !seekVerified ? 5 : 0;
}
} // namespace

int wmain(int argc,wchar_t** argv) try {
    bool show=false,audible=false;
    bool live=false;
    double returnTo=-1,observeLength=0;
    int seekLength=0;
    Mode mode=Mode::Inspect;
    for(int i=1;i<argc;++i) {
        std::wstring a=argv[i];
        if(a==L"--live") live=true;
        else if(a==L"--return-to" && i+1<argc) {
            returnTo=std::stod(argv[++i]);
            if(!(returnTo>=0 && returnTo<1e7)) return 2;
        }
        else if(a==L"--web") mode=Mode::Web;
        else if(a==L"--seek-test" && i+1<argc) {
            seekLength=std::stoi(argv[++i]);
            if(seekLength<35 || seekLength>999999) return 2;
        }
        else if(a==L"--observe-playback" && i+1<argc) {
            observeLength=std::stod(argv[++i]);
            if(!(observeLength>=1 && observeLength<1e7)) return 2;
        }
        else if(a==L"--sync-test") mode=Mode::Sync;
        else if(a==L"--login-test") mode=Mode::Login;
        else if(a==L"--shortcut-test") mode=Mode::Shortcut;
        else if(a==L"--fullscreen-test") mode=Mode::Fullscreen;
        else if(a==L"--show") show=true;
        else if(a==L"--audible") audible=true;
        else return 2;
    }
    if((live && mode==Mode::Inspect) || (returnTo>=0 && !live)) return 2;
    if((observeLength || seekLength) && (mode!=Mode::Inspect || audible)) return 2;
    if(seekLength && (observeLength || show)) return 2;
    init_apartment(apartment_type::single_threaded);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto appId=L"OverlaySync.MediaProbe.P"+std::to_wstring(GetCurrentProcessId());
    check_hresult(SetCurrentProcessExplicitAppUserModelID(appId.c_str()));
    std::wcout<<std::fixed<<std::setprecision(3);
    wchar_t exe[32768]{};
    auto len=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
    if(len==0 || len>=std::size(exe)) return 1;
    const auto base=fs::path(exe).parent_path()/L"tests";
    if(mode==Mode::Sync || mode==Mode::Login || mode==Mode::Shortcut || mode==Mode::Fullscreen) {
        if(live || show || audible) return 2;
        if(mode==Mode::Shortcut) return shortcutTrial(base.parent_path());
        if(mode==Mode::Fullscreen) {
            if(int result=fullscreenTrial(base.parent_path())) return result;
            return abemaFullscreenTrial(base.parent_path());
        }
        if(mode==Mode::Login) {
            if(int result=loginTrial(base.parent_path(),true)) return result;
            if(int result=loginTrial(base.parent_path(),false)) return result;
            return surveyTrial(base.parent_path());
        }
        WebPlayer web;
        return syncTrial(web,base.parent_path());
    }
    expected=L"location.protocol==='file:'";
    const auto url=L"file:///"+(base/L"media-controls.html").generic_wstring();
    WebPlayer web;
    web.prepare(true);
    LPWSTR version=nullptr;
    if(SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr,&version))) {
        std::wcout<<L"WebView2 "<<version<<L" local fixture"<<std::endl;
        CoTaskMemFree(version);
    }
    Microsoft::WRL::ComPtr<ICoreWebView2_8> audio;
    check_hresult(web.view.As(&audio));
    if(!audible) check_hresult(audio->put_IsMuted(TRUE));
    web.installPlayback(expected,PlaybackSite::standard);
    if(!web.direct) return 3;
    check_hresult(web.view->Navigate(url.c_str()));
    if(seekLength) return seekTrial(web,seekLength);
    if(observeLength && show) {
        // Only the explicitly requested probe UI should be discoverable on
        // the taskbar. The overlay's normal player remains a tool window.
        ShowWindow(web.window,SW_HIDE);
        SetWindowTextW(web.window,L"OverlaySync - playback observation");
        SetWindowLongW(web.window,GWL_STYLE,WS_CAPTION|WS_SYSMENU);
        SetWindowLongW(web.window,GWL_EXSTYLE,WS_EX_APPWINDOW);
        if(!SetWindowPos(web.window,nullptr,0,0,0,0,
            SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)) throw_last_error();
        RECT rect{};
        GetClientRect(web.window,&rect);
        check_hresult(web.controller->put_Bounds(rect));
        ShowWindow(web.window,SW_SHOWNOACTIVATE);
    }
    if(show) web.toggle(nullptr);
    if(observeLength) return observePlayback(web,observeLength);
    State s;
    auto begin=GetTickCount64();
    ULONGLONG playingAt=0;
    for(int i=0;GetTickCount64()-begin<(show?120000u:30000u);++i) {
        pump(500);
        if(!IsWindow(web.window)) return 3;
        s=read(web,i%4==1);
        if(!s.usable()) {playingAt=0;continue;}
        if(!playingAt) {
            playingAt=GetTickCount64();
            if(s.paused) evaluate(web,L"window.__vrcPlayback.invoke('play')");
        }
        if(GetTickCount64()-playingAt>3300) break;
    }
    s=read(web);
    BOOL playing=FALSE;
    check_hresult(audio->get_IsDocumentPlayingAudio(&playing));
    std::wcout<<L"Document audio="<<playing<<L" WebView muted="<<!audible<<std::endl;
    auto actions=webActions(web);
    if(!s.usable()) return 3;
    if(mode==Mode::Inspect) return 0;
    auto result=trial(web,actions,s,live,returnTo);
    if(mode==Mode::Web) webActions(web);
    return result;
} catch(const hresult_error& e) {
    std::wcerr<<L"HRESULT "<<std::hex<<unsigned(e.code().value)<<L" "<<e.message().c_str()<<std::endl;
    return 1;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
