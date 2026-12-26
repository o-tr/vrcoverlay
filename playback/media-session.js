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
  const displayed=e=>e.getClientRects().length>0 &&
    (!e.checkVisibility || e.checkVisibility({opacityProperty:true,visibilityProperty:true}));
  const visible=v=>v.clientWidth>0 && v.clientHeight>0 && displayed(v);
  // A player may keep the feature's duration while it displays an ad counter.
  // Only test short visible labels. Never send page text to the host.
  function adVisible() {
    const label=/^(?:広告|CM|Ad(?:s|vertisement)?)\s*(?:$|[:：(\[（·・●\-0-9]|をスキップ|の残り|が終了)/i;
    for(const e of document.querySelectorAll('[aria-label], [role="timer"], span, div')) {
      const name=e.getAttribute('aria-label');
      const text=e.childElementCount===0 ? e.textContent?.trim() : '';
      if(!(name && name.length<65 && label.test(name.trim()) || text && text.length<65 && label.test(text))) continue;
      if(displayed(e)) return true;
    }
    return false;
  }
  // Netflix can keep the watch URL and replace the feature with a
  // recommendation preview, including the Media Session action target.
  let netflixLength=0, postplay=false;
  function netflixPostplay(v) {
    const prompt=document.querySelectorAll(
      '[data-uia*="postplay" i],[class*="postplay" i],[data-uia*="post-play" i],[class*="post-play" i]');
    if([...prompt].some(displayed) || v?.ended) postplay=true;
    else if(v && !v.error && v.readyState>=1 && Number.isFinite(v.duration) && v.duration>0) {
      // A preview can outlive the prompt. Only the original title can
      // release the hold without a fresh document.
      if(postplay && !v.paused && !v.seeking && Math.abs(v.duration-netflixLength)<=2) postplay=false;
      if(!postplay) netflixLength=v.duration;
    }
    return postplay;
  }
  function singleNicoVideo() {
    const videos=document.querySelectorAll('video[data-name="video-content"]');
    const v=videos[0];
    return videos.length===1 && !v.error && !v.ended ? v : null;
  }
  const playingAlongside=v=>v?.paused && [...document.querySelectorAll('video')].some(
    other=>other!==v && !other.paused && !other.ended && visible(other));
  // The fullscreen control belongs to the player, even while a separate
  // preroll is playing. Never use this more permissive check for seeking.
  let readyButton=null, expandedSince=null, fullscreenAttempts=0, retryAt=0;
  function prepareNicoFullscreen() {
    if(document.fullscreenElement) return "done";
    const v=singleNicoVideo();
    const panel=v?.closest(".PlayerPresenter");
    if(!panel || !visible(panel)) {
      readyButton=expandedSince=null;
      return "wait";
    }
    const now=performance.now();
    const {left,top,width,height}=panel.getBoundingClientRect();
    const fillsView=Math.abs(left)<=4 && Math.abs(top)<=4 &&
      Math.abs(width-window.innerWidth)<=8 && Math.abs(height-window.innerHeight)<=8;
    const exit=panel.querySelector('button[aria-label="全画面表示を終了"]');
    const ad=playingAlongside(v) || adVisible();
    // The button can change before layout settles. Keep watching through
    // the ad-to-feature transition in case the site rebuilds the player.
    if(fillsView && exit && !ad && v.readyState>=1 && visible(v)) {
      expandedSince??=now;
      return now-expandedSince>=1000 ? "fullscreen" : "wait";
    }
    expandedSince=null;
    const button=panel.querySelector('button[aria-label="全画面表示する"]');
    if(exit || fillsView || !button || button.disabled || button.form ||
       (!ad && (v.readyState<1 || !visible(v)))) {
      readyButton=null;
      return "wait";
    }
    // Wait for two consecutive host polls with the same enabled control.
    // Leave one attempt for the feature if the preroll ignored our clicks.
    if(fullscreenAttempts>=3) return now<retryAt ? "wait" : "done";
    if(readyButton!==button) {readyButton=button;return "wait";}
    if(now<retryAt || (ad && fullscreenAttempts>=2)) return "wait";
    readyButton=null;
    fullscreenAttempts++;
    retryAt=now+2000;
    button.click();
    return "wait";
  }
  const abemaPlayer=v=>v.matches("video.com-a-Video__video-element") &&
    v.closest(".c-vod-EpisodePlayerContainer-screen .com-vod-VODScreen__player");
  // Only accept a single playing video inside the actual feature player,
  // or the exact video we paused when checking whether it can resume.
  // Trailers on the detail page, the mini-player and hidden preloads cannot
  // be selected for a write just because they have the largest layout.
  function streamingContent(held=null) {
    if((site!=="prime" && site!=="abema") || !onWatchPage()) return null;
    let content=null;
    for(const v of document.querySelectorAll("video")) {
      if(v.ended || (v.paused && v!==held) || !visible(v)) continue;
      if(content || v.error || v.seeking || v.readyState<1 ||
         v.clientWidth<window.innerWidth/2 || v.clientHeight<window.innerHeight/2) return null;
      const box=v.getBoundingClientRect();
      if(box.right<=0 || box.bottom<=0 || box.left>=window.innerWidth || box.top>=window.innerHeight)
        return null;
      if(site==="prime") {
        if(!v.closest("#dv-web-player") || !v.closest(".atvwebplayersdk-video-surface")) return null;
      } else if(!abemaPlayer(v)) return null;
      content=v;
    }
    return content;
  }
  // A background WebView can reject ABEMA's fullscreen request. Report only
  // the episode's rectangle so the host can fit it without changing the page.
  function abemaFrame(elements) {
    if(document.fullscreenElement) return "done";
    const videos=[...elements].filter(v=>abemaPlayer(v) && visible(v));
    const v=videos[0];
    if(videos.length!==1 || v.error || v.ended || v.readyState<1 || playingAlongside(v)) return "wait";
    const {left,top,width,height}=v.getBoundingClientRect();
    const w=window.innerWidth,h=window.innerHeight;
    // At high DPI the site's minimum player size can extend past the
    // right or bottom edge. The host can grow the viewport on those sides.
    if(!(w>0 && h>0 && width>=w/2 && height>=h/2 && left>=0 && top>=0 &&
         left<=w/2 && top<=h/2)) return "wait";
    return ["frame",left/w,top/h,width/w,height/h];
  }
  let abemaRequested=false;
  // Called only on the requested top-level watch/detail page. The host stops
  // polling on completion so later user choices are never toggled back.
  function preparePlayer(checkingSurvey=false) {
    if(!onWatchPage()) return "wait";
    if(site==="abema") {
      // The first-play survey is a dialog on the episode page. Let the user
      // handle it, without inspecting any answers or submitting the form.
      const prompt=document.querySelector('.com-onboarding-OnboardingModalDemographicSurvey__body');
      if(prompt && visible(prompt)) {abemaRequested=true;return "input";}
      // The host owns the prompt window, even if the document was reloaded.
      if(checkingSurvey) return "resume";
      if(document.querySelector('[role="dialog"],[role="alertdialog"]')) return "wait";
      const videos=document.querySelectorAll("video");
      if(videos.length) return abemaFrame(videos);
      if(abemaRequested) return "wait";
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
    if(site==="nico") return prepareNicoFullscreen();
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
    if(e.target===candidate?.video || e.target===sync?.video || e.target===pausedMedia?.video ||
       e.target===pausedMedia?.element ||
       (ms && (sync?.video===ms || candidate?.video===ms || pausedMedia?.video===ms)))
      resetMedia();
  },true);
  // Read each candidate's layout at most once. The common single-video
  // page needs no layout reads to select a clock at all.
  function largestVideo() {
    const videos=document.querySelectorAll("video");
    if(videos.length===1) return videos[0].ended && site!=="netflix" ? null : videos[0];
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
    if(site==="nico" && onWatchPage()) {
      // The ad label can disappear before the preroll stops. Don't send
      // transport commands through either Media Session or the video.
      const feature=singleNicoVideo();
      if(playingAlongside(feature)) return {ad:true};
      content=feature && visible(feature) ? feature : null;
    }
    if(!published || paused===null) {
      video=content ?? largestVideo();
      if(!video) return null;
      paused=video.paused;
    }
    if(published) {
      // A site can change playbackState without publishing a new position.
      // If the site missed a local pause, freeze our estimate at the request
      // time even when the next QR arrives several seconds later.
      const held=pausedMedia?.video===ms && pausedMedia.element;
      if(held) paused=held.paused;
      const until=paused && held ? pausedMedia.when : now;
      const age=position.paused?0:Math.max(0,until-position.when)/1000;
      const at=clamp(position.position+position.rate*age,0,position.duration);
      if(position.paused!==paused) position={...position,position:at,paused,when:now};
      return {video:ms,content,currentTime:at,duration:position.duration,playbackRate:position.rate,
              paused,readyState:4};
    }
    return {video,content,currentTime:video.currentTime,duration:video.duration,playbackRate:video.playbackRate,
            paused,readyState:video.readyState,seeking:video.seeking,error:video.error,ended:video.ended};
  }
  function newSync(video) {
    release();
    if(pausedMedia?.video!==video) pausedMedia=null;
    return sync={video,
      lastGoal:null, tick:0, lastJump:-Infinity, lastRequest:0, attempts:0, loading:false, direction:0, since:0};
  }
  // A published clock and the site's feature must refer to the same media.
  function matchesClock(v,content) {
    if(content.readyState<1 || content.seeking || !sameRate(content.playbackRate,1)) return false;
    if(v.video!==ms) return v.video===content;
    return Number.isFinite(content.duration) && Math.abs(content.duration-v.duration)<=2 &&
      Math.abs(content.currentTime-v.currentTime)<=1;
  }
  function syncPause(api,s,v,motion,now) {
    const stop=motion==="paused";
    if(!stop && motion!=="running") return;
    if(!stop && !pausedMedia) {s.command=null;return;}
    const held=pausedMedia?.element;
    if((held?.paused ?? v.paused)===stop) {
      if(stop && !pausedMedia) return "paused";
      if(!stop) pausedMedia=null;
      s.command=null;
      return;
    }
    const action=stop?"pause":"play";
    let element=held;
    // Verify a way to resume before stopping. Only the three approved
    // services may use HTML media controls, never a generic video.
    if(held || !handlers.has(action) || (stop && !handlers.has("play"))) {
      if(!stop && !held) return "unavailable";
      element=site==="nico" ? v.content : streamingContent(held);
      if(!element || (held && held!==element) || !matchesClock(v,element) ||
         element.paused===stop || typeof element.pause!=="function" || typeof element.play!=="function")
        return "unavailable";
    }
    // A successful dispatch does not imply that playback actually changed.
    // Recheck on subsequent QR observations and bound ignored requests.
    if(s.command?.action!==action) s.command={action,attempts:0,next:0};
    if(now<s.command.next) return "settling";
    if(s.command.attempts>=3) {
      // An ignored pause did not give us ownership of a future manual one.
      if(stop) pausedMedia=null;
      return "unavailable";
    }
    s.command.next=now+1000;
    ++s.command.attempts;
    if(handlers.has(action)) {
      if(api.invoke(action)!=="called") return "unavailable";
    } else {
      try {
        if(stop) element.pause();
        else Promise.resolve(element.play()).catch(()=>{});
      } catch {return "threw";}
    }
    if(stop) pausedMedia={video:v.video,element,when:now};
    else if(element ? !element.paused : v.video!==ms && !v.video.paused) pausedMedia=null;
    return stop?"pause":"resume";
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
      const ad=v?.ad || ((v || site==="netflix") && adVisible());
      if(site==="netflix" && onWatchPage() && !ad && netflixPostplay(v)) {
        release(true);
        return ["postplay",null,null,null,second];
      }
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
      if(!jump && loading && motion!=="paused" && !(motion==="running" && pausedMedia))
        return result("waiting");
      // The ad indicator can appear later than the first decoded frames.
      // QR loss releases transport ownership, not the identity of the video.
      if(contentSeconds || afterAd || site==="prime" || site==="abema" || site==="netflix") {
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
      const transport=syncPause(this,s,v,motion,now);
      if(transport) return result(transport);
      if(moving && v.paused) return result("paused");
      if(!jump && loading) return result("waiting");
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
        return result(motion==="paused" && pausedMedia?"paused":"aligned");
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
          if(site==="nico") content=v.content;
          else content=streamingContent(pausedMedia?.element);
        }
        if(fallback && !content) return result("unavailable");
        if(content) {
          if(!matchesClock(v,content) || (moving && content.paused)) return result("waiting");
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
