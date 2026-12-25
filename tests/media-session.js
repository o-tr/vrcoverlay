// Observe the standard web Media Session API in the probe's own top page.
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
  const update = Object.getOwnPropertyDescriptor(proto, "setPositionState");
  if (update?.value) {
    Object.defineProperty(proto, "setPositionState", {...update, value:function setPositionState(state) {
      const result=Reflect.apply(update.value,this,arguments);
      if (this===ms) {
        position=state && Number.isFinite(state.position) ?
          {position:state.position, duration:state.duration, rate:state.playbackRate||1, when:performance.now()} : null;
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
  Object.defineProperty(proto, "setActionHandler", {...desc, value:setActionHandler});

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
  function restore(s) {
    if(!s || s.rate===null) return;
    clearTimeout(s.timer);
    // Leave a speed selected by the viewer or the site alone.
    try { if(sameRate(s.video.playbackRate,s.rate)) s.video.playbackRate=1; }
    catch { s.blocked=true; }
    s.rate=null;
  }
  function release(forgetMedia=false) {
    restore(sync);
    sync=null;
    if(forgetMedia) candidate=null;
  }
  window.addEventListener("pagehide",()=>release(true));
  for(const event of ["loadstart","emptied"]) window.addEventListener(event,e=>{
    if(e.target===candidate?.video || e.target===sync?.video) release(true);
  },true);
  function adjust(s,error) {
    if(s.blocked) return false;
    const desired=1+Math.round(clamp(error*.35,-.05,.05)*100)/100;
    try {
      if(!sameRate(s.video.playbackRate,desired)) s.video.playbackRate=desired;
      s.rate=desired;
      if(!sameRate(s.video.playbackRate,desired)) {
        s.blocked=true;
        restore(s);
        return false;
      }
    } catch { s.blocked=true; restore(s); return false; }
    // Do not leave a temporary rate behind if host updates stop.
    clearTimeout(s.timer);
    s.timer=setTimeout(()=>restore(s),1600);
    return true;
  }
  function newSync(video) {
    release();
    return sync={video, rate:null, blocked:false, timer:0, pausedByUs:false,
      lastGoal:null, tick:0, lastJump:-Infinity, lastRequest:0, attempts:0, direction:0, since:0};
  }

  Object.defineProperty(window,"__vrcMediaTrial", {value:Object.freeze({
    release,
    adVisible,
    align(second,motion="sample",sent=0,seekOnly=false,contentSeconds=0) {
      const v=[...document.querySelectorAll("video")].filter(v=>!v.ended)
        .sort((a,b)=>b.clientWidth*b.clientHeight-a.clientWidth*a.clientHeight)[0];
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
        restore(sync);
        return result("waiting");
      }
      const now=performance.now();
      // The ad indicator can appear later than the first decoded frames.
      // QR loss releases transport ownership, not the identity of the video.
      if(contentSeconds || seekOnly || afterAd) {
        if(candidate?.video!==v) candidate={video:v,since:now};
        if(now-candidate.since<2000) return ["content",null,null,null,second];
        afterAd=false;
      }
      const s=sync?.video===v ? sync : newSync(v);
      const elapsed=(now-s.tick)/1000;
      if(s.lastGoal!==null && (second<s.lastGoal-2 || second>s.lastGoal+elapsed+2)) {
        s.lastJump=-Infinity;
        s.attempts=0;
        s.direction=0;
        restore(s);
      }
      s.tick=now;
      s.lastGoal=second;
      if(!sameRate(v.playbackRate,s.rate ?? 1)) {
        // An asynchronous rate reset by the viewer/site must not be fought
        // on every poll. Re-enable rate adjustment on a fresh sync session.
        if(s.rate!==null) s.blocked=true;
        restore(s);
        return result("manual-rate");
      }
      if(seekOnly || !moving || v.paused || v.readyState<3) restore(s);
      // Pause only after several fresh identical QRs. Never auto-resume a
      // manually paused video or infer a pause from loss of the QR clock.
      if(motion==="paused" && !v.paused) {
        if(!handlers.has("pause") || !handlers.has("play")) return result("unavailable");
        if(!s.pausedByUs) s.pausedByUs=this.invoke("pause")==="called";
        return result(s.pausedByUs?"pause":"unavailable");
      }
      if(motion==="running" && s.pausedByUs) {
        s.pausedByUs=false;
        if(v.paused) { this.invoke("play"); return result("resume"); }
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
      const coarse=magnitude>5 || (moving && magnitude>1.20 && stable) ||
                   (motion==="paused" && magnitude>1.25 && !s.attempts);
      // Give a small miss more time before repeating a seek. In players
      // snapping to adjacent keyframes this reduces landing twice on one.
      const retryDelay=magnitude<1.7 ? 2000 : 1500;
      const retry=s.attempts===0 || (moving && s.attempts===1 && sinceJump>=retryDelay) ||
                  (magnitude>5 && sinceJump>=5000 && s.attempts<3);
      if(coarse && retry) {
        restore(s);
        // A service may land before the requested keyframe. Allow one
        // measured follow-up, then let small rate changes close the gap.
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
      if(magnitude>5) return result("cooldown");
      if(!moving) return result("aligned");
      if(seekOnly) {
        // QR measurement noise near 1.2 s must not rearm the retry budget.
        // A real jump resets it separately, even if the site ignored a seek.
        if(magnitude<=.5) s.attempts=0;
        return result("aligned");
      }
      if(magnitude<=(s.rate===null ? .15 : .075)) {
        restore(s);
        s.attempts=0;
        s.direction=0;
        return result("aligned");
      }
      if(!stable) { restore(s); return result("measuring"); }
      if(coarse && s.attempts===1 && sinceJump<retryDelay) return result("settling");
      return result(adjust(s,error)?"adjusting":"limited");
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
