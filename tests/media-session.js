// Observe the standard Media Session API of this WebView's top page only.
// The platform has no getter or public JS dispatch method for these callbacks.
(() => {
  "use strict";
  if (window !== window.top || !navigator.mediaSession || typeof MediaSession === "undefined") return;
  const ms = navigator.mediaSession;
  const handlers = new Map(), seen = new Set();
  const actions = new Set(["play","pause","seekto","seekforward","seekbackward","stop","nexttrack","previoustrack"]);
  const proto = MediaSession.prototype;
  const desc = Object.getOwnPropertyDescriptor(proto, "setActionHandler");
  if (!desc?.value) return;
  const native = desc.value;
  let outcome = "idle";
  let sync = null;
  let afterAd=false;
  let candidate=null;
  let position = null;
  let pausedMedia = null;
  const update = Object.getOwnPropertyDescriptor(proto, "setPositionState");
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
    const result = Reflect.apply(native, this, arguments);
    if (this === ms && actions.has(action)) {
      seen.add(action);
      if (typeof listener === "function") handlers.set(action, listener);
      else handlers.delete(action);
    }
    return result;
  }
  Object.defineProperty(ms, "setActionHandler", {...desc, value:setActionHandler});

  const clamp=(x,min,max)=>Math.max(min,Math.min(max,x));
  const sameRate=(a,b)=>Math.abs(a-b)<.001;
  // A player may keep the feature's duration while it displays an ad counter.
  // Only test short visible labels. Never send page text to the host.
  function adVisible() {
    const label=/^(?:広告|Ad(?:s|vertisement)?)\s*(?:$|[:：(\[（·・●\-0-9])/i;
    for(const e of document.querySelectorAll('[aria-label], [role="timer"], span, div')) {
      const name=e.getAttribute('aria-label');
      const text=e.childElementCount===0 ? e.textContent?.trim() : '';
      if(!(name && name.length<65 && label.test(name.trim()) || text && text.length<65 && label.test(text))) continue;
      if(e.getClientRects().length && (!e.checkVisibility || e.checkVisibility({opacityProperty:true,visibilityProperty:true}))) return true;
    }
    return false;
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
       sync?.video===ms || candidate?.video===ms || pausedMedia===ms)
      resetMedia();
  },true);
  // Prefer the site's published clock. Some sites only register action
  // handlers. In that case read media state without writing to the element.
  function playback(now) {
    const state=ms.playbackState;
    const published=position && Number.isFinite(position.duration) && position.duration>0;
    let paused=state==="paused"?true:state==="playing"?false:null;
    let video;
    if(!published || paused===null) {
      video=[...document.querySelectorAll("video")].filter(v=>!v.ended)
        .sort((a,b)=>b.clientWidth*b.clientHeight-a.clientWidth*a.clientHeight)[0];
      if(!video) return null;
      paused??=video.paused;
    }
    if(published) {
      // A site can change playbackState without publishing a new position.
      // Freeze the last running clock and exclude paused time on resume.
      const age=position.paused?0:Math.max(0,now-position.when)/1000;
      const at=clamp(position.position+position.rate*age,0,position.duration);
      if(position.paused!==paused) position={...position,position:at,paused,when:now};
      return {video:ms,currentTime:at,duration:position.duration,playbackRate:position.rate,
              paused,readyState:4};
    }
    return {video,currentTime:video.currentTime,duration:video.duration,playbackRate:video.playbackRate,
            paused,readyState:video.readyState,seeking:video.seeking,error:video.error};
  }
  function newSync(video) {
    release();
    if(pausedMedia!==video) pausedMedia=null;
    return sync={video,
      lastGoal:null, tick:0, lastJump:-Infinity, lastRequest:0, attempts:0, direction:0, since:0};
  }

  Object.defineProperty(window,"__vrcMediaTrial", {value:Object.freeze({
    release,
    adVisible,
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
      if(!v || v.error || !Number.isFinite(at) || !Number.isFinite(v.duration) || v.readyState<2 ||
         v.seeking || latency>500 || !Number.isFinite(second) || second<0 || second>=v.duration) {
        return result("waiting");
      }
      // The ad indicator can appear later than the first decoded frames.
      // QR loss releases transport ownership, not the identity of the video.
      if(contentSeconds || afterAd) {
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
      if(moving && v.readyState<3) return result("waiting");
      const error=second-at;
      const magnitude=Math.abs(error);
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
      const coarse=magnitude>5 || !moving || stable;
      // Give a small miss more time before repeating a seek. In players
      // snapping to adjacent keyframes this reduces landing twice on one.
      const retryDelay=magnitude<1.7 ? 2000 : 1500;
      const retry=s.attempts===0 || (moving && s.attempts===1 && sinceJump>=retryDelay) ||
                  (magnitude>5 && sinceJump>=5000 && s.attempts<3);
      if(coarse && retry) {
        // A service may land before the requested keyframe. Allow one
        // measured follow-up while the error still exceeds one second.
        // Calculate the previous landing error against the actual request,
        // so a refinement of the QR clock cannot count as a missed seek.
        const miss=s.attempts && moving ? s.lastRequest+sinceJump/1000-at : 0;
        const bias=direction*Math.max(0,Math.min(direction*miss,magnitude));
        const lead=Math.abs(miss)<=5 ? clamp(bias*.85,-1.5,2.5) : 0;
        const requested=clamp(second+lead,0,Math.max(0,v.duration-.05));
        const action=handlers.has("seekto")?"seekto":requested>=at?"seekforward":"seekbackward";
        if(!handlers.has(action)) return result("unavailable");
        s.lastJump=now;
        s.lastRequest=requested;
        ++s.attempts;
        s.direction=0;
        return result(this.invoke(action,action==="seekto"?requested:Math.abs(requested-at)),requested);
      }
      return result(coarse?"cooldown":"measuring");
    },
    state() {
      return {
        active:[...handlers.keys()], seen:[...seen], outcome,
        clock:position ? {...position, age:(performance.now()-position.when)/1000} : null,
        monitoring:ms.setActionHandler === setActionHandler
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
})();
