// The host installs this function at document start on the exact QR page.
// Only the native route classifier can enable site-specific controls.
(function installPlayback(site) {
  "use strict";
  if (window !== window.top) return;
  const watchPath=window.location?.pathname;
  const onWatchPage=()=>watchPath && window.location.pathname===watchPath;
  // Nico reads the fullscreen button's mode while initializing the watch
  // page. Keep unrelated settings, including their expiration metadata.
  function preferBrowserFullscreen() {
    const record=x=>x!==null && typeof x==="object" && !Array.isArray(x);
    try {
      const key="nvpc:watch";
      const stored=window.localStorage.getItem(key);
      const watch=stored===null ? {data:{}} : JSON.parse(stored);
      if(!record(watch?.data)) return;
      const size=watch.data.fullscreenSize;
      if(size!==undefined && (!record(size) || size.data==="browser")) return;
      watch.data.fullscreenSize={meta:{},...size,data:"browser"};
      window.localStorage.setItem(key,JSON.stringify(watch));
    } catch {
      // If storage is unavailable or malformed, use the site's current mode.
    }
  }
  if(site==="nico" && onWatchPage()) preferBrowserFullscreen();
  // Media Session has no getter or public JS dispatch method for callbacks.
  const ms = navigator.mediaSession;
  const handlers = new Map(), seen = new Set();
  const actions = new Set(["play","pause","seekto","seekforward","seekbackward","stop","nexttrack","previoustrack"]);
  const proto = ms && typeof MediaSession!=="undefined" && MediaSession.prototype;
  const handler = proto && Object.getOwnPropertyDescriptor(proto,"setActionHandler");
  let outcome = "idle";
  let sync = null;
  let afterAd=false;
  let candidate=null;
  let position = null;
  let pausedMedia = null;
  const update = proto && Object.getOwnPropertyDescriptor(proto, "setPositionState");
  if (update?.value) {
    Object.defineProperty(ms, "setPositionState", {...update, value:function setPositionState(state) {
      const result=Reflect.apply(update.value,this,arguments);
      if (this===ms) {
        position=state && Number.isFinite(state.position) ?
          {position:state.position,duration:state.duration,rate:state.playbackRate||1,
           paused:ms.playbackState==="paused",when:performance.now()} : null;
      }
      return result;
    }});
  }
  function setActionHandler(action, listener) {
    const result = Reflect.apply(handler.value, this, arguments);
    if (this === ms && actions.has(action)) {
      seen.add(action);
      if (typeof listener === "function") handlers.set(action, listener);
      else handlers.delete(action);
    }
    return result;
  }
  if(handler?.value) Object.defineProperty(ms,"setActionHandler",{...handler,value:setActionHandler});

  const clamp=(x,min,max)=>Math.max(min,Math.min(max,x));
  const sameRate=(a,b)=>Math.abs(a-b)<.001;
  // A player may keep the feature's duration while it displays an ad counter.
  // Only test short visible labels. Never send page text to the host.
  function adVisible() {
    const label=/^(?:広告|CM|Ad(?:s|vertisement)?)\s*(?:$|[:：(\[（·・●\-0-9]|をスキップ|の残り|が終了)/i;
    for(const e of document.querySelectorAll('[aria-label], [role="timer"], span, div')) {
      const name=e.getAttribute('aria-label');
      const text=e.childElementCount===0 ? e.textContent?.trim() : '';
      if(!(name && name.length<65 && label.test(name.trim()) || text && text.length<65 && label.test(text))) continue;
      if(e.getClientRects().length && (!e.checkVisibility || e.checkVisibility({opacityProperty:true,visibilityProperty:true}))) return true;
    }
    return false;
  }
  const visible=v=>v.clientWidth>0 && v.clientHeight>0 && v.getClientRects().length>0 &&
    (!v.checkVisibility || v.checkVisibility({opacityProperty:true,visibilityProperty:true}));
  function nicoContent() {
    if(site!=="nico" || !onWatchPage()) return null;
    // Ads can have their own playing element alongside the paused feature.
    // Never fall back to a generic video selector for a write.
    const videos=[...document.querySelectorAll('video[data-name="video-content"]')]
      .filter(v=>!v.error && !v.ended && visible(v));
    if(videos.length!==1) return null;
    const content=videos[0];
    if(content.paused && [...document.querySelectorAll('video')].some(
      v=>v!==content && !v.paused && !v.ended && visible(v))) return null;
    return content;
  }
  // Only accept a single playing video inside the actual feature player.
  // Trailers on the detail page, the mini-player and hidden preloads cannot
  // be selected for a write just because they have the largest layout.
  function streamingContent() {
    if((site!=="prime" && site!=="abema") || !onWatchPage()) return null;
    let content=null;
    for(const v of document.querySelectorAll("video")) {
      if(v.ended || v.paused || !visible(v)) continue;
      if(content || v.error || v.seeking || v.readyState<1 ||
         v.clientWidth<window.innerWidth/2 || v.clientHeight<window.innerHeight/2) return null;
      const box=v.getBoundingClientRect();
      if(box.right<=0 || box.bottom<=0 || box.left>=window.innerWidth || box.top>=window.innerHeight)
        return null;
      if(site==="prime") {
        if(!v.closest("#dv-web-player") || !v.closest(".atvwebplayersdk-video-surface")) return null;
      } else if(!v.matches("video.com-a-Video__video-element") ||
                !v.closest(".c-vod-EpisodePlayerContainer-screen .com-vod-VODScreen__player")) return null;
      content=v;
    }
    return content;
  }
  let abemaRequested=false, abemaPrompt=false;
  // Called only on the requested top-level watch/detail page. The host stops
  // polling on completion so later user choices are never toggled back.
  function preparePlayer() {
    if(!onWatchPage()) return "wait";
    if(site==="abema") {
      // The first-play survey is a dialog on the episode page. Let the user
      // handle it, without inspecting any answers or submitting the form.
      const prompt=document.querySelector('.com-onboarding-OnboardingModalDemographicSurvey__body');
      if(prompt && visible(prompt)) {abemaPrompt=true;return "input";}
      if(abemaPrompt || document.querySelector('video')) return "done";
      if(abemaRequested || document.querySelector('[role="dialog"],[role="alertdialog"]')) return "wait";
      // The sidebar and recommendations can say "free" even for a paid title.
      const free=document.querySelectorAll('.com-video-EpisodeTitleBlock .com-shared-viewing_type-ViewingTypeLabel__text--free');
      if(free.length!==1 || !visible(free[0]) || free[0].textContent.trim()!=="無料" || adVisible()) return "wait";
      if(handlers.has("play")) {
        abemaRequested=true;
        this.invoke("play");
        return "wait";
      }
      const buttons=document.querySelectorAll('.c-vod-EpisodePlayerContainer__play-button-overlay button.com-tv-PlayActionButton');
      const b=buttons[0];
      if(buttons.length!==1 || !visible(b) || b.disabled || b.form || b.innerText.trim()!=="視聴する") return "wait";
      abemaRequested=true;
      b.click();
      return "wait";
    }
    if(site==="nico") {
      if(document.fullscreenElement) return "done";
      const v=nicoContent();
      if(!v || v.readyState<1 || adVisible()) return "wait";
      const presenter=v.closest(".PlayerPresenter");
      if(presenter?.querySelector('button[aria-label="全画面表示を終了"]')) return "done";
      const button=presenter?.querySelector('button[aria-label="全画面表示する"]');
      if(!button || button.disabled) return "wait";
      button.click();
      return "fullscreen";
    }
    if(site!=="prime") return "done";
    const content=streamingContent();
    if(!content || content.readyState<2 || adVisible()) return "wait";
    if(!content.muted) return "done";
    const focus=document.activeElement;
    if(focus?.isContentEditable || focus?.matches("input,textarea,select,iframe")) return "wait";
    return "unmute";
  }
  function release(forgetMedia=false) {
    sync=null;
    if(forgetMedia) {candidate=null;pausedMedia=null;}
  }
  function resetMedia() {
    position=null;
    release(true);
  }
  window.addEventListener("pagehide",resetMedia);
  for(const event of ["loadstart","emptied"]) window.addEventListener(event,e=>{
    if(e.target===candidate?.video || e.target===sync?.video || e.target===pausedMedia ||
       (ms && (sync?.video===ms || candidate?.video===ms || pausedMedia===ms)))
      resetMedia();
  },true);
  // Read each candidate's layout at most once. The common single-video
  // page needs no layout reads to select a clock at all.
  function largestVideo() {
    const videos=document.querySelectorAll("video");
    if(videos.length===1) return videos[0].ended ? null : videos[0];
    let best=null,area=-1;
    for(const video of videos) {
      if(video.ended) continue;
      const size=video.clientWidth*video.clientHeight;
      if(size>area) {best=video;area=size;}
    }
    return best;
  }
  // Prefer the site's published clock. Some sites only register action
  // handlers. In that case read media state without writing to the element.
  function playback(now) {
    const state=ms?.playbackState;
    const published=position && position.duration>0;
    let paused=state==="paused"?true:state==="playing"?false:null;
    let video,content;
    if(!published || paused===null) {
      if(site==="nico") content=nicoContent();
      video=content ?? largestVideo();
      if(!video) return null;
      paused??=video.paused;
    }
    if(published) {
      // A site can change playbackState without publishing a new position.
      // Freeze the last running clock and exclude paused time on resume.
      const age=position.paused?0:Math.max(0,now-position.when)/1000;
      const at=clamp(position.position+position.rate*age,0,position.duration);
      if(position.paused!==paused) position={...position,position:at,paused,when:now};
      return {video:ms,content,currentTime:at,duration:position.duration,playbackRate:position.rate,
              paused,readyState:4};
    }
    return {video,content,currentTime:video.currentTime,duration:video.duration,playbackRate:video.playbackRate,
            paused,readyState:video.readyState,seeking:video.seeking,error:video.error};
  }
  function newSync(video) {
    release();
    if(pausedMedia!==video) pausedMedia=null;
    return sync={video,
      lastGoal:null, tick:0, lastJump:-Infinity, lastRequest:0, attempts:0, loading:false, direction:0, since:0};
  }

  Object.defineProperty(window,"__vrcPlayback", {value:Object.freeze({
    release,
    adVisible,
    preparePlayer,
    align(second,motion="sample",sent=0,contentSeconds=0) {
      const now=performance.now();
      const v=playback(now);
      const at=v?.currentTime ?? null;
      const moving=motion==="running" || motion==="coast";
      const latency=sent ? Math.max(0,Date.now()-sent) : 0;
      if(moving) second+=latency/1000;
      const result=(status,request=null)=>[status,at,v?.playbackRate ?? null,request,second];
      // A preroll may have an advancing clock, working play/pause handlers
      // and the exact same URL as the feature. Its time is not QR drift.
      const ad=v && adVisible();
      if(ad || (contentSeconds && (!v || !Number.isFinite(v.duration) ||
          Math.abs(v.duration-contentSeconds)>2 || v.error))) {
        if(ad) afterAd=true;
        release(true);
        return [ad?"ad":"content",null,null,null,second];
      }
      if(!v || v.error || !Number.isFinite(at) || v.seeking || latency>500 ||
         !Number.isFinite(second) || second<0 || (contentSeconds && second>=contentSeconds)) {
        return result("waiting");
      }
      const error=second-at;
      const magnitude=Math.abs(error);
      const jump=magnitude>5;
      // A streaming player can report only the current segment's duration.
      // Seeking via its handler is what requests the distant segment. Keep
      // the readiness checks for small corrections during a buffer stall.
      const loading=!Number.isFinite(v.duration) || second>=v.duration || v.readyState<(moving?3:2);
      if(!jump && loading) return result("waiting");
      // The ad indicator can appear later than the first decoded frames.
      // QR loss releases transport ownership, not the identity of the video.
      if(contentSeconds || afterAd || site==="prime" || site==="abema") {
        if(candidate?.video!==v.video) candidate={video:v.video,since:now};
        if(now-candidate.since<2000) return ["content",null,null,null,second];
        afterAd=false;
      }
      const s=sync?.video===v.video ? sync : newSync(v.video);
      const elapsed=(now-s.tick)/1000;
      if(s.lastGoal!==null && (second<s.lastGoal-2 || second>s.lastGoal+elapsed+2)) {
        s.lastJump=-Infinity;
        s.attempts=0;
        s.direction=0;
      }
      s.tick=now;
      s.lastGoal=second;
      // The site or viewer owns the playback rate, including on release.
      if(!sameRate(v.playbackRate,1)) return result("manual-rate");
      // Pause only after several fresh identical QRs. Never auto-resume a
      // manually paused video or infer a pause from loss of the QR clock.
      if(motion==="paused" && !v.paused) {
        if(!handlers.has("pause") || !handlers.has("play")) return result("unavailable");
        if(!pausedMedia && this.invoke("pause")==="called") pausedMedia=v.video;
        return result(pausedMedia?"pause":"unavailable");
      }
      if(motion==="running" && pausedMedia===v.video) {
        pausedMedia=null;
        if(v.paused) return result(this.invoke("play")==="called"?"resume":"unavailable");
      }
      if(moving && v.paused) return result("paused");
      const direction=Math.sign(error);
      if(direction!==s.direction) { s.direction=direction; s.since=now; }
      const stable=now-s.since>=350;
      const sinceJump=now-s.lastJump;
      // Ignore the first few frames during a seek. Confirm the landing by
      // reading the player rather than assuming it honored the exact target.
      if(sinceJump<450) return result(moving?"settling":"cooldown");
      if(magnitude<=1) {
        // Do not rearm retries on jitter around the one-second boundary.
        if(magnitude<=.5) s.attempts=0;
        s.direction=0;
        return result("aligned");
      }
      const coarse=jump || !moving || stable;
      // Give a small miss more time before repeating a seek. In players
      // snapping to adjacent keyframes this reduces landing twice on one.
      const retryDelay=magnitude<1.7 ? 2000 : 1500;
      // Allow one final request if the site ignored our last attempt
      // during loading and has since made the destination available.
      const retry=s.attempts===0 || (moving && s.attempts===1 && sinceJump>=retryDelay) ||
                  (jump && sinceJump>=5000 && s.attempts<3) ||
                  (jump && s.attempts===3 && s.loading && !loading && sinceJump>=retryDelay);
      if(coarse && retry) {
        // A service may land before the requested keyframe. Allow one
        // measured follow-up while the error still exceeds one second.
        // Calculate the previous landing error against the actual request,
        // so a refinement of the QR clock cannot count as a missed seek.
        const miss=s.attempts && moving ? s.lastRequest+sinceJump/1000-at : 0;
        const bias=direction*Math.max(0,Math.min(direction*miss,magnitude));
        const lead=Math.abs(miss)<=5 ? clamp(bias*.85,-1.5,2.5) : 0;
        const end=contentSeconds || (v.duration>second ? v.duration : Infinity);
        const requested=clamp(second+lead,0,Math.max(0,end-.05));
        const action=handlers.has("seekto")?"seekto":requested>=at?"seekforward":"seekbackward";
        const fallback=!handlers.has(action);
        let content=null;
        if(fallback) {
          if(site==="nico") content=v.content===undefined ? nicoContent() : v.content;
          else content=streamingContent();
        }
        if(fallback && !content) return result("unavailable");
        if(content) {
          if(content.readyState<1 || content.seeking || (moving && content.paused) ||
             (v.video!==ms && v.video!==content) || !sameRate(content.playbackRate,1)) return result("waiting");
          // If the site supplies its own clock it must describe this same video.
          if(v.video===ms && (!Number.isFinite(content.duration) ||
             Math.abs(content.duration-v.duration)>2 || Math.abs(content.currentTime-at)>1)) return result("waiting");
          if(site!=="nico" && (!Number.isFinite(content.duration) || requested>=content.duration)) return result("waiting");
        }
        s.lastJump=now;
        s.lastRequest=requested;
        s.loading=loading;
        ++s.attempts;
        s.direction=0;
        if(content) {
          try {content.currentTime=requested;}
          catch {return result("threw",requested);}
          return result("media-seek",requested);
        }
        return result(this.invoke(action,action==="seekto"?requested:Math.abs(requested-at)),requested);
      }
      return result(coarse?"cooldown":"measuring");
    },
    state() {
      return {
        active:[...handlers.keys()], seen:[...seen], outcome,
        clock:position ? {...position, age:(performance.now()-position.when)/1000} : null,
        monitoring:ms?.setActionHandler === setActionHandler
      };
    },
    invoke(action, value) {
      const fn=handlers.get(action);
      if (!fn || !["pause","play","seekto","seekbackward","seekforward"].includes(action)) return "unavailable";
      const arg={action};
      if (action.startsWith("seek")) {
        if (!Number.isFinite(value) || value<0) return "invalid";
        if (action==="seekto") {arg.seekTime=value;arg.fastSeek=false;}
        else arg.seekOffset=value;
      }
      try {
        outcome="called";
        const result=Reflect.apply(fn,undefined,[arg]);
        Promise.resolve(result).then(()=>outcome="returned",()=>outcome="rejected");
      } catch {outcome="threw";}
      return outcome;
    }
  })});
})
