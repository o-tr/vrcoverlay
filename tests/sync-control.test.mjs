import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';

const script=readFileSync(new URL('../playback/media-session.js',import.meta.url),'utf8');
const catalogue=readFileSync(new URL('../playback/netflix-catalogue.js',import.meta.url),'utf8');

test('Netflix waits for visible catalogue controls on a complete browse page',()=>{
  const origin='https://www.netflix.com';
  const location=new URL(origin+'/browse');
  const link={getClientRects:()=>[{}],checkVisibility:()=>true,
    get textContent(){assert.fail('Read link text')}};
  let links=[],nav=null;
  const document={readyState:'complete',querySelector:s=>{
    assert.equal(s,'nav,[role="navigation"],[data-uia*="navigation" i]');
    return nav;
  },querySelectorAll:s=>{
    assert.equal(s,'a[href*="/browse/my-list"],a[href*="/browse/genre/"]');
    return links;
  }};
  const ready=()=>runInNewContext(catalogue,{document,location});
  assert.equal(ready(),false);
  nav={};
  assert.equal(ready(),false);
  links=[{getClientRects:()=>[]},{getClientRects:()=>[{}],checkVisibility:()=>false}];
  assert.equal(ready(),false);
  links.push(link);
  assert.equal(ready(),true);
  document.readyState='interactive';
  assert.equal(ready(),false);
  document.readyState='complete';
  location.pathname='/jp/browse/genre/10';
  assert.equal(ready(),true);
  for(const href of ['/ProfilesGate','/login','/browse-extra','https://www.netflix.com.example/browse']) {
    location.href=new URL(href,origin).href;
    assert.equal(ready(),false);
  }
});

// Discrete-time transport with a video position the controller can only read.
// Both the wall clock and any imprecision of the registered seek are explicit.
function fixture({initial=20,delay=0,land=t=>t,canAdjust=true,url,site='standard',noSession=false,localStorage}={}) {
  let now=0,at=initial,rate=1,pending=null;
  const seeks=[],control=[],rates=[],labels=[];
  class MediaSession { setActionHandler(){} setPositionState(){} }
  const ms=new MediaSession();
  const video={
    duration:9000,clientWidth:1280,clientHeight:720,readyState:4,paused:false,ended:false,seeking:false,
    get currentTime(){return at},getClientRects:()=>[{}],
    get playbackRate(){return rate},
    set playbackRate(value){
      if(!canAdjust) throw Error('Unsupported');
      rate=value;
      rates.push(value);
    }
  };
  const events=new Map();
  const location=url && new URL(url);
  const videos=[video],content=[];
  const document={querySelectorAll:selector=>selector==='video'?videos:
    selector==='video[data-name="video-content"]'?content:labels};
  const win={addEventListener:(name,fn)=>events.set(name,fn),location,localStorage,innerWidth:1280,innerHeight:720};
  win.top=win;
  const env={window:win,navigator:noSession?{}:{mediaSession:ms},MediaSession,
    performance:{now:()=>now},Date:{now:()=>100000+now},document};
  const install=runInNewContext(script,env);
  install(site);
  const api=win.__vrcPlayback;
  ms.setActionHandler('seekto',({seekTime})=>{
    seeks.push(seekTime);
    pending={time:now+delay,position:land(seekTime,seeks.length)};
    video.seeking=true;
  });
  ms.setActionHandler('pause',()=>{control.push('pause');video.paused=true});
  ms.setActionHandler('play',()=>{control.push('play');video.paused=false});
  function advance(ms) {
    const end=now+ms;
    while(now<end) {
      const next=Math.min(end,pending?.time??Infinity);
      if(!video.paused && !video.seeking && video.readyState>=3) at+=(next-now)*rate/1000;
      now=next;
      if(pending && now>=pending.time) {
        at=pending.position;
        pending=null;
        video.seeking=false;
      }
    }
  }
  function run(goal,sec) {
    const result=[];
    for(let t=0;t<sec*1000;t+=250) {
      const target=goal+t/1000;
      const [status]=api.align(target,'running');
      result.push({t,target,status,error:at-target,rate});
      advance(250);
    }
    return result;
  }
  function label(text,visible=true,aria=false) {
    labels.length=0;
    if(text) labels.push({getAttribute:()=>aria?text:null,textContent:aria?'':text,
      childElementCount:0,getClientRects:()=>[{}],checkVisibility:()=>visible});
  }
  const emit=(name,target=video)=>events.get(name)?.({target});
  return {api,ms,video,run,advance,seeks,rates,control,label,emit,location,document,videos,content};
}

function netflixFixture() {
  const p=fixture({site:'netflix',url:'https://www.netflix.com/watch/123'});
  const all=p.document.querySelectorAll;
  p.document.querySelectorAll=s=>s.includes('postplay') ?
    (p.prompt?[{getClientRects:()=>[{}],checkVisibility:()=>p.prompt==='visible'}]:[]) : all(s);
  return p;
}

test('Netflix holds all transport during postplay, even if a trailer takes over the same page',()=>{
  const p=netflixFixture();
  p.prompt='hidden';
  assert.equal(p.api.align(8999)[0],'content');
  p.advance(2000);
  assert.equal(p.api.align(8999)[0],'called');
  p.advance(300);
  p.prompt='visible';
  assert.equal(p.api.align(8999)[0],'postplay');
  p.emit('emptied');
  p.videos[0]={...p.video,currentTime:0,duration:35};
  p.api.release();
  for(const prompt of ['visible',null]) {
    p.prompt=prompt;
    for(const motion of ['running','paused','sample','coast']) {
      p.advance(2000);
      const row=p.api.align(40,motion,0,9000);
      assert.equal(row[0],'postplay');
      assert.equal(row[1],null);
      assert.equal(row.length,5);
    }
  }
  assert.deepEqual(p.seeks,[8999]);
  assert.deepEqual(p.control,[]);
  p.videos[0]=p.video;
  assert.equal(p.api.align(40,'running')[0],'content');
  p.advance(2000);
  assert.equal(p.api.align(40,'running')[0],'called');
  assert.deepEqual(p.seeks,[8999,40]);
});

test('Netflix distinguishes ended media from ads and manual pauses',()=>{
  const p=netflixFixture();
  p.video.paused=true;
  assert.equal(p.api.align(50,'running')[0],'content');
  p.advance(2000);
  assert.equal(p.api.align(50,'running')[0],'paused');
  p.video.ended=true;
  p.label('広告');
  assert.equal(p.api.align(50,'running')[0],'ad');
  p.label('');
  assert.equal(p.api.align(50,'running')[0],'postplay');
  p.videos.length=0;
  assert.equal(p.api.align(50,'running')[0],'postplay');
  assert.deepEqual(p.seeks,[]);
  assert.deepEqual(p.control,[]);
});

test('Netflix resumes seeks after ads even with only a partial timeline',()=>{
  const p=netflixFixture();
  p.video.duration=600;
  assert.equal(p.api.align(3000,'running')[0],'content');
  p.advance(500);
  p.label('広告');
  assert.equal(p.api.align(3000,'running')[0],'ad');
  p.advance(90000);
  p.label('');
  assert.equal(p.api.align(3000,'running')[0],'content');
  assert.deepEqual(p.seeks,[]);
  p.advance(2000);
  assert.equal(p.api.align(3002,'running')[0],'called');
  assert.deepEqual(p.seeks,[3002]);
});

function nicoFixture(options={}) {
  const p=fixture({url:'https://www.nicovideo.jp/watch/sm123',site:'nico',...options});
  p.ms.setActionHandler('seekto',null);
  p.content.push(p.video);
  const read=Object.getOwnPropertyDescriptor(p.video,'currentTime').get;
  p.writes=[];
  Object.defineProperty(p.video,'currentTime',{get:read,set:value=>p.writes.push(value)});
  p.box={left:24,top:108,width:753,height:476};
  p.presenter={
    clientWidth:753,clientHeight:476,getClientRects:()=>[{}],getBoundingClientRect:()=>p.box,
    querySelector:s=>s==='button[aria-label="全画面表示する"]'?p.button:
      s==='button[aria-label="全画面表示を終了"]'?p.exitButton:null
  };
  p.video.closest=selector=>selector==='.PlayerPresenter'?p.presenter:null;
  p.clicks=0;
  p.button={click:()=>++p.clicks};
  p.expand=()=>{
    p.exitButton={click:()=>assert.fail('unexpected exit')};
    p.box={left:1,top:1,width:1278,height:718};
  };
  p.poll=(ms=500)=>{p.advance(ms);return p.api.preparePlayer()};
  return p;
}

test('Nico seeks the feature only when no applicable Media Session action exists',()=>{
  const p=nicoFixture();
  p.ms.setActionHandler('seekto',({seekTime})=>p.seeks.push(seekTime));
  p.ms.setActionHandler('seekforward',({seekOffset})=>p.seeks.push(seekOffset));
  assert.equal(p.api.align(1800,'running')[0],'called');
  p.ms.setActionHandler('seekto',null);
  assert.equal(p.api.align(500,'running')[0],'called');
  assert.deepEqual(p.seeks,[1800,480]);
  assert.deepEqual(p.writes,[]);
  assert.equal(p.api.align(12,'running')[0],'media-seek');
  assert.deepEqual(p.writes,[12]);
  p.ms.setActionHandler('seekto',()=>{throw Error('site refused')});
  assert.equal(p.api.align(1800,'running')[0],'threw');
  assert.deepEqual(p.writes,[12]);
});

test('Nico can jump past unbuffered content without Media Session and respects manual settings',()=>{
  const p=nicoFixture({url:'https://www.nicovideo.jp/watch/so123',noSession:true});
  assert.equal(p.api.align(21,'running')[0],'aligned');
  p.video.paused=true;
  assert.equal(p.api.align(1800,'running')[0],'paused');
  p.video.paused=false;
  p.video.playbackRate=1.25;
  assert.equal(p.api.align(1800,'running')[0],'manual-rate');
  p.video.playbackRate=1;
  p.video.readyState=1;
  p.video.duration=25;
  assert.equal(p.api.align(1800,'running')[0],'media-seek');
  assert.equal(p.api.align(1800,'running')[0],'settling');
  assert.deepEqual(p.writes,[1800]);
});

test('Nico refuses hidden, ambiguous, mismatched and off-site players',()=>{
  for(const change of [
    p=>{p.content.length=0},
    p=>p.content.push({...p.video}),
    p=>{p.video.checkVisibility=()=>false},
    p=>{p.location.pathname='/watch/sm999'}
  ]) {
    const p=nicoFixture();
    change(p);
    p.api.align(1800);
    assert.deepEqual(p.writes,[]);
    assert.equal(p.poll(),'wait');
    assert.equal(p.poll(),'wait');
    assert.equal(p.clicks,0);
  }
  for(const url of ['https://www.nicovideo.jp.example/watch/sm123',
    'https://www.nicovideo.jp/watch/sm1a','https://www.nicovideo.jp/watch/sm123?custom=1',
    'https://www.netflix.com/watch/123']) {
    const p=nicoFixture({url,site:'standard'});
    assert.equal(p.api.align(1800,'running')[0],'unavailable');
    assert.equal(p.api.preparePlayer('nico'),'done');
    assert.deepEqual(p.writes,[]);
  }
});

test('Nico waits for an enabled control and confirms both the exit label and browser layout',()=>{
  const p=nicoFixture();
  p.button.disabled=true;
  assert.equal(p.poll(),'wait');
  p.button.disabled=false;
  assert.equal(p.poll(),'wait');
  p.button={...p.button};
  assert.equal(p.poll(),'wait');
  assert.equal(p.clicks,0);
  assert.equal(p.poll(),'wait');
  assert.equal(p.clicks,1);
  p.exitButton={};
  assert.equal(p.poll(2200),'wait');
  p.expand();
  assert.equal(p.poll(),'wait');
  assert.equal(p.poll(),'wait');
  assert.equal(p.poll(),'fullscreen');
  assert.equal(p.clicks,1);
});

test('Nico can expand during a preroll without using the ad or the paused feature for seeking',()=>{
  for(const label of [true,false]) {
    const p=nicoFixture();
    p.video.paused=true;
    if(label) {
      p.label('広告');
      p.video.readyState=0;
    } else p.videos.push({...p.video,paused:false});
    assert.equal(p.poll(),'wait');
    assert.equal(p.poll(),'wait');
    assert.equal(p.clicks,1);
    p.expand();
    assert.equal(p.poll(),'wait');
    assert.equal(p.poll(3000),'wait');
    p.api.align(1800);
    assert.deepEqual(p.writes,[]);
    p.ms.setActionHandler('seekto',({seekTime})=>p.seeks.push(seekTime));
    p.advance(3000);
    assert.equal(p.api.align(1800)[0],'ad');
    assert.deepEqual(p.seeks,[]);
    assert.deepEqual(p.control,[]);
    p.label('');
    p.videos.length=1;
    p.video.paused=false;
    p.video.readyState=4;
    assert.equal(p.poll(),'wait');
    assert.equal(p.poll(1000),'fullscreen');
    assert.equal(p.clicks,1);
  }
});

test('Nico retries a missed click and restores a layout lost at the end of a preroll',()=>{
  const p=nicoFixture();
  p.label('広告');
  p.poll();
  p.poll();
  p.poll(1500);
  assert.equal(p.clicks,1);
  p.poll();
  assert.equal(p.clicks,2);
  p.poll(3000);
  assert.equal(p.clicks,2);
  const normal=p.box;
  p.expand();
  assert.equal(p.poll(),'wait');
  p.label('');
  p.exitButton=null;
  p.box=normal;
  p.poll();
  p.poll();
  assert.equal(p.clicks,3);
  p.expand();
  assert.equal(p.poll(),'wait');
  assert.equal(p.poll(1000),'fullscreen');
});

test('Nico bounds failed requests and leaves existing fullscreen and unrelated controls alone',()=>{
  const p=nicoFixture();
  for(let i=0;i<12;++i) p.poll(2000);
  assert.equal(p.clicks,3);
  assert.equal(p.poll(),'done');
  p.document.fullscreenElement={};
  assert.equal(p.api.preparePlayer(),'done');
  for(const change of [
    q=>{q.document.fullscreenElement={}},
    q=>q.expand(),
    q=>{q.expand();q.exitButton=null},
    q=>{q.button.form={}},
    q=>{q.presenter.checkVisibility=()=>false},
    q=>{q.video.closest=()=>null},
    q=>{q.video.readyState=0}
  ]) {
    const q=nicoFixture();
    change(q);
    for(let i=0;i<5;++i) q.poll();
    assert.equal(q.clicks,0);
  }
});

test('Nico sets browser mode at document start and preserves all other preferences and metadata',()=>{
  let stored=null;
  const keys=[];
  const localStorage={
    getItem:key=>{keys.push(['read',key]);return stored},
    setItem:(key,value)=>{keys.push(['write',key]);stored=value}
  };
  nicoFixture({localStorage});
  assert.deepEqual(keys,[['read','nvpc:watch'],['write','nvpc:watch']]);
  assert.deepEqual(JSON.parse(stored),{data:{fullscreenSize:{data:'browser',meta:{}}}});
  const settings={data:{
    isCommentListExpanded:{data:false,meta:{expire:123456789}},
    fullscreenSize:{data:'monitor',meta:{existing:true}},
    commentListReverse:{data:true,meta:{}}
  },version:1};
  stored=JSON.stringify(settings);
  nicoFixture({localStorage});
  settings.data.fullscreenSize.data='browser';
  assert.deepEqual(JSON.parse(stored),settings);
  keys.length=0;
  nicoFixture({localStorage});
  assert.deepEqual(keys,[['read','nvpc:watch']]);
  keys.length=0;
  for(const url of ['https://www.nicovideo.jp/my/','https://account.nicovideo.jp/login',
                    'https://www.amazon.co.jp/gp/video/detail/abc','https://www.nicovideo.jp.example/watch/sm1'])
    fixture({localStorage,url});
  assert.deepEqual(keys,[]);
  for(const raw of ['{','null','[]','{"data":[]}','{"data":{"fullscreenSize":true}}']) {
    stored=raw;
    const p=nicoFixture({localStorage});
    assert.equal(stored,raw);
    assert.equal(p.api.align(1800,'running')[0],'media-seek');
  }
  assert.ok(nicoFixture({localStorage:{getItem(){throw Error('unavailable')}}}).api);
});

function abemaFixture() {
  const p=streamingFixture('abema');
  p.box={left:80,top:90,width:960,height:540};
  p.video.getBoundingClientRect=()=>p.box;
  p.ms.setActionHandler('play',null);
  p.videos.length=0;
  const visible={clientWidth:100,clientHeight:32,getClientRects:()=>[{}]};
  p.badges=[{...visible,textContent:'無料'}];
  p.buttons=[{...visible,innerText:'視聴する',click:()=>p.control.push('click')}];
  p.dialog=null;
  p.prompt=null;
  const {querySelectorAll}=p.document;
  p.document.querySelectorAll=s=>{
    if(s==='.com-video-EpisodeTitleBlock .com-shared-viewing_type-ViewingTypeLabel__text--free') return p.badges;
    if(s==='.c-vod-EpisodePlayerContainer__play-button-overlay button.com-tv-PlayActionButton') return p.buttons;
    return querySelectorAll(s);
  };
  p.document.querySelector=s=>{
    if(s==='.com-onboarding-OnboardingModalDemographicSurvey__body') return p.prompt;
    if(s==='[role="dialog"],[role="alertdialog"]') return p.dialog;
    assert.fail('Unexpected interaction with '+s);
  };
  return p;
}

test('ABEMA prefers a registered play action and never retries an action or a button click',()=>{
  for(const action of ['play','click']) {
    const p=abemaFixture();
    if(action==='play') p.ms.setActionHandler('play',()=>p.control.push('play'));
    assert.equal(p.api.preparePlayer(),'wait');
    p.ms.setActionHandler('play',null);
    assert.equal(p.api.preparePlayer(),'wait');
    assert.deepEqual(p.control,[action]);
    p.videos.push(p.video);
    assert.deepEqual([...p.api.preparePlayer()],['frame',.0625,.125,.75,.75]);
    assert.deepEqual(p.control,[action]);
  }
});

test('ABEMA ignores paid, ambiguous, obscured and off-page controls',()=>{
  for(const change of [
    p=>{p.badges.length=0},
    p=>p.badges.push({...p.badges[0]}),
    p=>{p.badges[0].textContent='プレミアム'},
    p=>{p.badges[0].checkVisibility=()=>false},
    p=>{p.buttons.length=0},
    p=>p.buttons.push({...p.buttons[0]}),
    p=>{p.buttons[0].disabled=true},
    p=>{p.buttons[0].form={}},
    p=>{p.buttons[0].innerText='登録して視聴する'},
    p=>{p.buttons[0].getClientRects=()=>[]},
    p=>{p.dialog={}},
    p=>p.label('広告'),
    p=>{p.location.pathname='/video/episode/12-34_s1_p6'},
    p=>{p.videos.push(p.video)}
  ]) {
    const p=abemaFixture();
    change(p);
    p.api.preparePlayer();
    assert.deepEqual(p.control,[]);
  }
});

test('ABEMA yields to the initial survey and never reads answers or resubmits',()=>{
  const p=abemaFixture();
  assert.equal(p.api.preparePlayer(),'wait');
  p.prompt={clientWidth:300,clientHeight:200,getClientRects:()=>[{}],
    get value(){assert.fail('read survey')},get textContent(){assert.fail('read survey')}};
  assert.equal(p.api.preparePlayer(),'input');
  assert.equal(p.api.preparePlayer(),'input');
  p.prompt=null;
  assert.equal(p.api.preparePlayer(true),'resume');
  assert.equal(abemaFixture().api.preparePlayer(true),'resume');
  assert.equal(p.api.preparePlayer(),'wait');
  p.videos.push(p.video);
  assert.deepEqual([...p.api.preparePlayer()],['frame',.0625,.125,.75,.75]);
  assert.deepEqual(p.control,['click']);
});

test('ABEMA measures the episode after layout changes without modifying playback',()=>{
  const p=abemaFixture();
  p.videos.push(p.video);
  p.video.readyState=0;
  assert.equal(p.api.preparePlayer(),'wait');
  p.video.readyState=2;
  p.video.paused=true;
  assert.deepEqual([...p.api.preparePlayer()],['frame',.0625,.125,.75,.75]);
  p.box={left:160,top:45,width:800,height:450};
  assert.deepEqual([...p.api.preparePlayer()],['frame',.125,.0625,.625,.625]);
  p.box={left:160,top:270,width:960,height:540};
  assert.deepEqual([...p.api.preparePlayer()],['frame',.125,.375,.75,.75]);
  p.document.fullscreenElement={};
  assert.equal(p.api.preparePlayer(),'done');
  assert.deepEqual(p.control,[]);
  assert.deepEqual(p.writes,[]);
  assert.deepEqual(p.rates,[]);
});

test('ABEMA does not fit mini players, obscured or ambiguous videos, or a different episode',()=>{
  for(const change of [
    p=>{p.video.closest=()=>null},
    p=>{p.video.matches=()=>false},
    p=>{p.video.checkVisibility=()=>false},
    p=>{p.video.error={}},
    p=>{p.video.ended=true},
    p=>p.videos.push({...p.video}),
    p=>{p.video.paused=true;p.videos.push({...p.video,paused:false,matches:()=>false})},
    p=>{p.dialog={}},
    p=>{p.box.left=-100},
    p=>{p.box.top=500},
    p=>{p.box.width=320;p.box.height=180},
    p=>{p.box.width=NaN},
    p=>{p.location.pathname='/video/episode/12-34_s1_p6'}
  ]) {
    const p=abemaFixture();
    p.videos.push(p.video);
    change(p);
    assert.equal(p.api.preparePlayer(),'wait');
    assert.deepEqual(p.control,[]);
  }
});

function streamingFixture(site,options={}) {
  const url=site==='prime' ? 'https://www.amazon.co.jp/gp/video/detail/abc?autoplay=1' :
    'https://abema.tv/video/episode/12-34_s1_p5';
  const p=fixture({url,site,...options});
  const selectors=site==='prime' ? ['#dv-web-player','.atvwebplayersdk-video-surface'] :
    ['.c-vod-EpisodePlayerContainer-screen .com-vod-VODScreen__player'];
  p.video.closest=s=>selectors.includes(s) ? {} : null;
  p.video.matches=s=>site==='abema' && s==='video.com-a-Video__video-element';
  p.video.getBoundingClientRect=()=>({left:0,top:0,right:1280,bottom:720});
  p.ms.setActionHandler('seekto',null);
  const read=Object.getOwnPropertyDescriptor(p.video,'currentTime').get;
  p.writes=[];
  Object.defineProperty(p.video,'currentTime',{get:read,set:value=>p.writes.push(value)});
  return p;
}

function withMediaControls(site) {
  const p=site==='nico'?nicoFixture():streamingFixture(site);
  p.video.pause=()=>{p.control.push('media-pause');p.video.paused=true};
  p.video.play=()=>{p.control.push('media-play');p.video.paused=false;return Promise.resolve()};
  p.ms.setActionHandler('pause',null);
  p.ms.setActionHandler('play',null);
  p.api.align(20,'running');
  p.advance(2100);
  return p;
}
for(const site of ['nico','prime','abema']) {
  test(site+' pauses and resumes only its own feature when Media Session is missing',()=>{
    const p=withMediaControls(site);
    assert.equal(p.api.align(22,'paused')[0],'pause');
    for(let i=0;i<16;i++) {
      p.advance(250);
      assert.equal(p.api.align(22,'paused')[0],'paused');
    }
    p.api.align(22,'coast');
    assert.equal(p.video.paused,true);
    assert.equal(p.api.align(23,'running')[0],'resume');
    assert.equal(p.video.paused,false);
    p.video.paused=true;
    p.api.align(125,'paused');
    p.api.align(24,'running');
    assert.deepEqual(p.control,['media-pause','media-play']);
    assert.deepEqual(p.writes,[]);
    assert.deepEqual(p.rates,[]);
  });
  test(site+' does not transfer automatic pause ownership to an ad or replacement video',()=>{
    for(const change of [
      p=>p.label('広告 1/2'),
      p=>p.emit('emptied'),
      p=>{p.location.pathname+='/other'},
      p=>{p.video.checkVisibility=()=>false},
      p=>{p.video.playbackRate=1.5},
      p=>{p.videos[0]=p.content[0]={...p.video}},
      p=>p.videos.push({...p.video,paused:false})
    ]) {
      const p=withMediaControls(site);
      p.api.align(22,'paused');
      change(p);
      p.api.align(23,'running');
      assert.deepEqual(p.control,['media-pause']);
    }
  });
  test(site+' can resume after a QR gap when the published clock missed the local pause',()=>{
    const p=withMediaControls(site);
    p.ms.playbackState='playing';
    p.ms.setPositionState({duration:9000,position:22.1});
    p.api.align(22,'running');
    p.advance(2100);
    assert.equal(p.api.align(24,'paused')[0],'pause');
    p.api.release();
    p.advance(5000);
    assert.equal(p.api.align(25,'running')[0],'resume');
    assert.deepEqual(p.control,['media-pause','media-play']);
  });
  test(site+' prefers registered transport and refuses unsafe fallback targets',()=>{
    const p=withMediaControls(site);
    p.ms.setActionHandler('pause',()=>{p.control.push('pause');p.video.paused=true});
    p.ms.setActionHandler('play',()=>{p.control.push('play');p.video.paused=false});
    p.api.align(22,'paused');
    p.api.align(23,'running');
    assert.deepEqual(p.control,['pause','play']);
    for(const change of [
      q=>q.label('CM 0:15'),
      q=>{q.video.checkVisibility=()=>false},
      q=>{q.video.seeking=true},
      q=>{q.location.pathname+='/other'},
      q=>{q.video.playbackRate=1.25},
      q=>{q.video.paused=true},
      q=>{q.video.play=null},
      q=>{q.ms.playbackState='playing';q.ms.setPositionState({position:450,duration:9000})},
      q=>{if(site==='nico') q.content.push({...q.video});else q.videos.push({...q.video})}
    ]) {
      const q=withMediaControls(site);
      change(q);
      q.api.align(22,'paused');
      q.api.align(23,'running');
      assert.deepEqual(q.control,[]);
    }
  });
}

test('a missed pause or resume is retried from observed state with a finite budget',()=>{
  const p=fixture();
  let stops=0,starts=0;
  p.ms.setActionHandler('pause',()=>{if(++stops===2)p.video.paused=true});
  p.ms.setActionHandler('play',()=>{if(++starts===2)p.video.paused=false});
  for(const command of ['paused','running']) {
    for(let i=0;i<8;i++) {
      p.api.align(21,command);
      p.advance(250);
    }
  }
  assert.equal(stops,2);
  assert.equal(starts,2);
  assert.equal(p.video.paused,false);
  stops=0;
  p.ms.setActionHandler('pause',()=>++stops);
  for(let i=0;i<80;i++) {p.api.align(22,'paused');p.advance(250)}
  assert.equal(stops,3);
  assert.deepEqual(p.seeks,[]);
});

test('a failed pause does not claim a later manual pause',()=>{
  const p=fixture();
  p.ms.setActionHandler('pause',()=>{});
  for(let i=0;i<20;i++) {p.api.align(20,'paused');p.advance(250)}
  p.video.paused=true;
  p.api.align(21,'running');
  assert.deepEqual(p.control,[]);
});

for(const site of ['prime','abema']) {
  test(site+' uses the exact feature only in the absence of a matching seek action',()=>{
    const p=streamingFixture(site);
    assert.equal(p.api.align(1800,'running')[0],'content');
    p.advance(2100);
    p.ms.setActionHandler('seekto',({seekTime})=>p.seeks.push(seekTime));
    p.ms.setActionHandler('seekforward',({seekOffset})=>p.seeks.push(seekOffset));
    assert.equal(p.api.align(1800,'running')[0],'called');
    p.ms.setActionHandler('seekto',null);
    assert.equal(p.api.align(340,'running')[0],'called');
    assert.deepEqual(p.seeks,[1800,317.9]);
    assert.deepEqual(p.writes,[]);
    assert.equal(p.api.align(10,'running')[0],'media-seek');
    assert.deepEqual(p.writes,[10]);
    p.ms.setActionHandler('seekto',()=>{throw Error('refused')});
    assert.equal(p.api.align(1800,'running')[0],'threw');
    assert.deepEqual(p.writes,[10]);
  });

  test(site+' allows a distant, unbuffered seek but ignores small drift and manual controls',()=>{
    const p=streamingFixture(site,{noSession:true});
    p.api.align(1800,'running');
    p.advance(2000);
    assert.equal(p.api.align(23,'running')[0],'aligned');
    p.video.playbackRate=1.25;
    assert.equal(p.api.align(1800,'running')[0],'manual-rate');
    p.video.playbackRate=1;
    p.video.paused=true;
    assert.equal(p.api.align(1800,'running')[0],'paused');
    p.video.paused=false;
    p.video.readyState=1;
    assert.equal(p.api.align(1800,'running')[0],'media-seek');
    assert.equal(p.api.align(1800,'running')[0],'settling');
    assert.deepEqual(p.writes,[1800]);
  });

  test(site+' cannot seek a preview, another title, an ad or an ambiguous player',()=>{
    for(const change of [
      p=>{p.video.closest=()=>null},
      p=>{p.video.checkVisibility=()=>false},
      p=>{p.video.clientWidth=220},
      p=>{p.video.getBoundingClientRect=()=>({right:-1})},
      p=>p.videos.push({...p.video,clientWidth:50}),
      p=>{p.video.error={}},
      p=>{p.video.seeking=true},
      p=>{p.video.duration=15},
      p=>{p.video.duration=Infinity},
      p=>{p.location.pathname+='_other'},
      p=>p.label('CM 0:15'),
      p=>p.label('広告をスキップ')
    ]) {
      const p=streamingFixture(site);
      p.api.align(1800,'running');
      p.advance(2100);
      change(p);
      p.api.align(1800,'running');
      assert.deepEqual(p.writes,[]);
    }
    const p=streamingFixture(site);
    p.ms.playbackState='playing';
    p.ms.setPositionState({position:300,duration:9000});
    p.api.align(1800,'running');
    p.advance(2100);
    assert.equal(p.api.align(1800,'running')[0],'waiting');
    assert.deepEqual(p.writes,[]);
  });
}

test('Prime requests a shortcut only for a single muted, playing feature with safe focus',()=>{
  const p=streamingFixture('prime');
  const prepare=()=>p.api.preparePlayer();
  p.video.muted=false;
  assert.equal(prepare(),'done');
  p.video.muted=true;
  p.video.paused=true;
  assert.equal(prepare(),'wait');
  p.video.paused=false;
  p.video.clientWidth=240;
  assert.equal(prepare(),'wait');
  p.video.clientWidth=1280;
  p.label('広告');
  assert.equal(prepare(),'wait');
  p.label('');
  p.videos.push({...p.video});
  assert.equal(prepare(),'wait');
  p.videos.pop();
  p.document.activeElement={matches:selector=>selector.includes('input')};
  assert.equal(prepare(),'wait');
  p.document.activeElement=null;
  assert.equal(prepare(),'unmute');
  assert.equal(p.video.muted,true);
});

test('selecting the read-only clock scans video sizes once and preserves ties',()=>{
  const p=fixture();
  let reads=0;
  function candidate(width,at,ended=false) {
    return {...p.video,currentTime:at,ended,
      get clientWidth(){++reads;return width},get clientHeight(){++reads;return 100}};
  }
  p.videos.splice(0,1,candidate(100,20));
  assert.equal(p.api.align(20)[1],20);
  assert.equal(reads,0);
  p.videos.push(candidate(500,25),candidate(1000,33,true),candidate(300,28),candidate(500,31));
  assert.equal(p.api.align(25)[1],25);
  assert.equal(reads,8);
  assert.deepEqual(p.seeks,[]);
});

test('Nico reuses the same verified feature for the clock and the fallback seek',()=>{
  const p=nicoFixture();
  let scans=0;
  const query=p.document.querySelectorAll;
  p.document.querySelectorAll=s=>{
    if(s==='video[data-name="video-content"]') ++scans;
    return query(s);
  };
  assert.equal(p.api.align(1800)[0],'media-seek');
  assert.equal(scans,1);
  p.ms.playbackState='playing';
  p.ms.setPositionState({duration:9000,position:20});
  p.advance(800);
  assert.equal(p.api.align(50)[0],'media-seek');
  assert.equal(scans,2);
  assert.deepEqual(p.writes,[1800,50]);
});

test('the published Media Session clock wins without inspecting the video',()=>{
  const p=fixture({initial:128});
  Object.defineProperty(p.video,'currentTime',{get(){throw Error('unexpected DOM clock read')}});
  p.ms.playbackState='playing';
  p.ms.setPositionState({duration:9000,position:18,playbackRate:1});
  p.advance(2000);
  assert.equal(p.api.align(20,'running')[0],'aligned');
  assert.equal(p.api.align(21,'running')[0],'aligned');
  p.ms.playbackState='paused';
  p.ms.setPositionState({duration:9000,position:20,playbackRate:1});
  p.advance(2000);
  assert.equal(p.api.align(20,'sample')[0],'aligned');
  assert.equal(p.api.align(20,'paused')[0],'paused');
  assert.equal(p.api.align(60,'paused')[0],'paused');
  p.ms.setActionHandler('seekto',null);
  assert.equal(p.api.align(60,'sample')[0],'unavailable');
  assert.deepEqual(p.seeks,[]);
  assert.deepEqual(p.rates,[]);
});
test('an incomplete Media Session only falls back for the missing state',()=>{
  const p=fixture();
  p.ms.setPositionState({duration:9000,position:10});
  Object.defineProperty(p.video,'currentTime',{get(){throw Error('unnecessary DOM position read')}});
  p.advance(2000);
  assert.equal(p.api.align(12,'running')[1],12);
  p.ms.playbackState='paused';
  assert.equal(p.api.align(12,'paused')[1],12);
  p.advance(5000);
  p.ms.playbackState='playing';
  assert.equal(p.api.align(12,'running')[1],12);
  p.advance(2000);
  assert.equal(p.api.align(14,'running')[1],14);
  assert.deepEqual(p.seeks,[]);
});
test('the fallback reads a frozen media element and uses only registered actions',()=>{
  const p=fixture();
  p.ms.setActionHandler('seekto',e=>p.seeks.push(e.seekTime));
  Object.freeze(p.video);
  assert.equal(p.api.align(35,'running')[0],'called');
  assert.deepEqual(p.seeks,[35]);
  p.api.release();
  assert.deepEqual(p.rates,[]);
});
test('preroll, delayed label and a mismatched clock never control transport',()=>{
  const p=fixture({initial:0});
  const sync=(target,mode='running')=>p.api.align(target,mode,0,8679);
  p.video.duration=898.689;
  for(let n=0;n<370;n++) {
    if(n===5) p.label('広告1/3● 1:13',true,true);
    if(n===305) p.label('');
    const row=sync(n/4+21,n%8===0?'paused':'running');
    assert.equal(row[0],n>=5 && n<305?'ad':'content');
    assert.equal(row[1],null);
    p.advance(250);
  }
  assert.deepEqual(p.control,[]);
  assert.deepEqual(p.seeks,[]);
  assert.deepEqual(p.rates,[]);
  // Same URL and same video element. The current QR supersedes every old one.
  p.video.duration=8678.795;
  for(let n=0;n<8;n++) {
    assert.equal(sync(950+n/4)[0],'content');
    p.advance(250);
  }
  assert.equal(sync(952)[0],'called');
  assert.deepEqual(p.seeks,[952]);
  p.advance(250);
  assert.equal(sync(952.25)[0],'settling');
  p.advance(250);
  assert.equal(sync(952.5)[0],'aligned');
});
test('a midroll with the same duration suspends all commands and resets ignored seeks',()=>{
  const p=fixture();
  const send=(at,motion='running')=>p.api.align(at,motion,0,9000)[0];
  let calls=0;
  p.ms.setActionHandler('seekto',()=>++calls);
  for(let i=0;i<48;i++) {send(100+i/4);p.advance(250)}
  assert.equal(calls,3);
  for(const marker of ['広告','広告 2/3','Ad 2 of 3','Advertisement']) {
    p.label(marker);
    assert.equal(send(112,'paused'),'ad');
    assert.equal(send(112),'ad');
    p.advance(250);
  }
  assert.deepEqual(p.control,[]);
  assert.equal(calls,3);
  p.label('広告',false);
  assert.equal(send(113),'content');
  p.advance(2000);
  assert.equal(send(115),'called');
  assert.equal(calls,4);
});
test('a QR gap preserves the feature check, a new media source or navigation clears it',()=>{
  for(const event of ['loadstart','emptied','pagehide','navigation']) {
    const p=fixture();
    const sync=at=>p.api.align(at,'running',0,9000)[0];
    p.label('Ad Astra');
    assert.equal(sync(20),'content');
    p.advance(2100);
    assert.equal(sync(22.1),'aligned');
    p.api.release();
    p.advance(470);
    assert.equal(sync(37.57),'called');
    assert.deepEqual(p.seeks,[37.57]);
    p.advance(500);
    if(event==='navigation') p.api.release(true);
    else p.emit(event);
    assert.equal(sync(60),'content');
    p.advance(1300);
    p.label('広告');
    assert.equal(sync(61.3),'ad');
    p.label('');
    p.advance(1000);
    assert.equal(sync(62.3),'content');
    assert.deepEqual(p.seeks,[37.57]);
  }
});
test('tracking never writes rate, including after imprecise seeks and a manual override',()=>{
  for(const delta of [-.65,.65,3.075,9,182]) {
    const p=fixture({initial:50,land:t=>t-3.075,delay:210});
    for(let i=0;i<340;i++) {
      p.api.align(50+delta+i/4,'running');
      p.advance(250);
    }
    p.api.release();
    assert.deepEqual(p.rates,[]);
    assert.ok(Math.abs(p.video.currentTime-(135+delta))<=5);
    assert.ok(p.seeks.length<=(Math.abs(delta)<1?0:2));
    p.video.playbackRate=1.25;
    const before=p.seeks.length;
    for(let i=0;i<16;i++) {p.api.align(200+i/4,'running');p.advance(250)}
    assert.equal(p.seeks.length,before);
    assert.deepEqual(p.rates,[1.25]);
  }
});
test('an ignored seek and QR jitter around the correction threshold do not cause a seek loop',()=>{
  const p=fixture();
  const attempts=[];
  p.ms.setActionHandler('seekto',({seekTime})=>attempts.push(seekTime));
  for(let i=0;i<120;i++) {
    // The service continues at normal speed, ignoring small adjustments.
    const jitter=i%4===0?-.035:.035;
    p.api.align(21.05+i/4+jitter,'running',0,9000);
    p.advance(250);
  }
  assert.equal(attempts.length,2);
  p.api.align(105,'running',0,9000);
  assert.equal(attempts.length,3);
  assert.equal(attempts[2],105);
  assert.deepEqual(p.rates,[]);
});

test('drift up to and including one second in either direction is left alone',()=>{
  for(const delta of [-1,-.72,0,.51,1]) {
    const p=fixture({initial:20+delta});
    p.run(20,21);
    assert.deepEqual(p.seeks,[]);
    assert.deepEqual(p.rates,[]);
    assert.equal(p.api.align(41,'sample')[0],'aligned');
    assert.equal(p.api.align(41,'paused')[0],'pause');
    assert.deepEqual(p.seeks,[]);
  }
});
test('a confirmed drift just over a second uses a seek in either direction',()=>{
  for(const delta of [-1.01,1.01]) {
    const p=fixture({initial:20+delta});
    p.run(20,4);
    assert.equal(p.seeks.length,1);
    assert.deepEqual(p.rates,[]);
  }
});
test('a large difference below the 5 s hard limit is corrected after confirmation',()=>{
  const p=fixture({initial:34.281706});
  const rows=p.run(39,3);
  assert.equal(p.seeks.length,1);
  assert.ok(Math.abs(rows.at(-1).error)<.1);
});
test('delayed, early landing receives a measured follow-up, not a seek loop',()=>{
  for(const lag of [.4,1.446,3.075]) {
    const p=fixture({initial:3450,delay:210,land:t=>t-lag});
    const rows=p.run(3789,25);
    assert.ok(p.seeks.length<=2);
    assert.ok(rows.slice(-8).every(r=>Math.abs(r.error)<=1));
    assert.deepEqual(p.rates,[]);
    assert.equal(p.video.playbackRate,1);
  }
});
test('coarse seek granularity does not cause a repeating snap back',()=>{
  for(let k=0;k<16;k++) {
    const p=fixture({initial:0,delay:185,land:t=>Math.floor(t/4)*4});
    const rows=p.run(200+.25*k,90);
    assert.ok(p.seeks.length<=2,'too many corrective seeks');
    assert.ok(rows.slice(-8).every(r=>Math.abs(r.error)<4.2));
    assert.deepEqual(p.rates,[]);
  }
});
test('a refined QR timestamp is not counted twice as a seek error',()=>{
  const p=fixture({initial:30});
  p.api.align(2,'sample');
  p.advance(250);
  const rows=p.run(3.63,5);
  assert.equal(p.seeks.length,2);
  const retry=rows.find(r=>r.status==='called');
  assert.ok(Math.abs(p.seeks[1]-retry.target)<.01);
  assert.ok(Math.abs(rows.at(-1).error)<.01);
});
test('a distant QR requests its exact time before the site loads the target segment',()=>{
  for(const [initial,duration,readyState,target] of [
    [232.93,898.689,4,5199.0855], [274.23,300,2,7592.078],
    [20,9000,1,1820], [20,NaN,1,1820], [20,Infinity,2,1820], [1820,9000,2,20]
  ]) {
    const p=fixture({initial,delay:2400});
    Object.assign(p.video,{duration,readyState});
    assert.equal(p.api.align(target,'running')[0],'called');
    assert.deepEqual(p.seeks,[target]);
    p.advance(2000);
    assert.equal(p.api.align(target+2,'running')[0],'waiting');
    assert.deepEqual(p.seeks,[target]);
    p.advance(400);
    Object.assign(p.video,{duration:9000,readyState:4});
    assert.equal(p.api.align(target,'running')[0],'aligned');
    assert.deepEqual(p.rates,[]);
  }
});
test('a provisional duration does not clip published or relative Media Session jumps',()=>{
  const p=fixture();
  p.ms.playbackState='playing';
  p.ms.setPositionState({duration:300,position:100});
  p.ms.setActionHandler('seekto',null);
  p.ms.setActionHandler('seekforward',e=>p.seeks.push(e.seekOffset));
  assert.equal(p.api.align(1900,'running')[0],'called');
  assert.deepEqual(p.seeks,[1800]);
  p.ms.setPositionState({duration:Infinity,position:200});
  Object.defineProperty(p.video,'currentTime',{get(){throw Error('unnecessary DOM clock read')}});
  assert.equal(p.api.align(3800,'running')[0],'called');
  assert.deepEqual(p.seeks,[1800,3600]);
});
test('an unbuffered jump still respects ads, known feature length, stale commands and retry limits',()=>{
  const p=fixture();
  p.video.readyState=1;
  p.video.duration=300;
  p.ms.setActionHandler('seekto',e=>p.seeks.push(e.seekTime));
  assert.equal(p.api.align(1800,'running',0,9000)[0],'content');
  assert.equal(p.api.align(1800,'running',99000)[0],'waiting');
  p.label('広告');
  assert.equal(p.api.align(1800,'running')[0],'ad');
  p.label('');
  assert.equal(p.api.align(1800,'running')[0],'content');
  p.advance(2000);
  assert.deepEqual(p.seeks,[]);
  p.run(1800,30);
  assert.equal(p.seeks.length,3);
  assert.equal(p.seeks[0],1800);
  p.video.duration=9000;
  assert.equal(p.api.align(9100,'running',0,9000)[0],'waiting');
  assert.equal(p.seeks.length,3);
  p.video.readyState=4;
  p.run(1830,30);
  assert.equal(p.seeks[3],1830);
  p.video.readyState=1;
  p.run(1860,10);
  p.video.readyState=4;
  p.run(1870,10);
  assert.equal(p.seeks.length,4);
});
test('manual speed, manual pause, small corrections while buffering and rate refusal are respected',()=>{
  const p=fixture({initial:10});
  p.video.playbackRate=1.25;
  p.run(20,3);
  assert.equal(p.video.playbackRate,1.25);
  p.video.playbackRate=1;
  p.video.paused=true;
  p.run(25,3);
  assert.equal(p.video.paused,true);
  p.video.paused=false;
  p.video.readyState=1;
  p.run(11,2);
  p.video.readyState=2;
  p.run(13,2);
  assert.deepEqual(p.seeks,[]);
  assert.deepEqual(p.control,[]);
  const blocked=fixture({canAdjust:false});
  blocked.run(20.6,6);
  assert.equal(blocked.video.playbackRate,1);
  assert.deepEqual(blocked.seeks,[]);
});
test('a site restoring normal speed is never overridden',()=>{
  const p=fixture();
  p.video.playbackRate=1.5;
  p.run(20.5,1);
  p.video.playbackRate=1;
  p.run(21.5,5);
  p.api.release();
  p.run(26.5,1);
  assert.deepEqual(p.rates,[1.5,1]);
});
test('a paused QR without pause controls cannot trigger periodic rewinds',()=>{
  const p=fixture();
  p.ms.setActionHandler('pause',null);
  for(let n=0;n<80;++n) {
    p.api.align(20,'paused');
    p.advance(250);
  }
  assert.deepEqual(p.seeks,[]);
  assert.deepEqual(p.control,[]);
});
test('an ignored seek has a bounded retry budget even with a large error',()=>{
  const p=fixture();
  const ignored=[];
  p.ms.setActionHandler('seekto',e=>ignored.push(e.seekTime));
  p.run(80,45);
  assert.equal(ignored.length,3);
  assert.ok(ignored[2]-ignored[1]>=5);
  p.run(10,1);
  assert.equal(ignored.length,4);
});
test('a QR gap preserves only the pause requested on the same media',()=>{
  for(const changed of [false,true]){
    const p=fixture();
    assert.equal(p.api.align(20,'paused')[0],'pause');
    p.api.release();
    p.advance(12500);
    if(changed) p.emit('emptied');
    p.api.align(20,'running');
    assert.deepEqual(p.control,changed?['pause']:['pause','play']);
  }
});
test('a real pause can resume, a manual pause remains manual',()=>{
  const p=fixture();
  p.api.align(20,'paused');
  assert.equal(p.video.paused,true);
  p.api.align(20,'paused');
  p.api.align(20,'running');
  assert.deepEqual(p.control,['pause','play']);
  p.video.paused=true;
  p.api.align(20,'paused');
  p.api.align(20,'running');
  assert.deepEqual(p.control,['pause','play']);
});
test('stopping sync, losing updates and seeking never write the playback rate',()=>{
  for(const action of ['stop','lost','manual','seeking']) {
    const p=fixture();
    p.run(20.65,1);
    assert.deepEqual(p.rates,[]);
    if(action==='stop') p.api.release();
    if(action==='lost') p.advance(1900);
    if(action==='manual') {p.video.playbackRate=1.25;p.api.release()}
    if(action==='seeking') {p.video.seeking=true;p.api.align(22,'running')}
    assert.deepEqual(p.rates,action==='manual'?[1.25]:[]);
  }
});
test('new user jumps are not suppressed as repeated corrections',()=>{
  const p=fixture({initial:7});
  p.api.align(33,'running');p.advance(250);
  p.api.align(12,'running');p.advance(250);
  assert.deepEqual(p.seeks,[33,12]);
});
test('relative Media Session fallback, latency compensation and stale command rejection',()=>{
  const p=fixture();
  p.ms.setActionHandler('seekto',null);
  const offsets=[];
  p.ms.setActionHandler('seekforward',e=>offsets.push(e.seekOffset));
  p.ms.setActionHandler('seekbackward',e=>offsets.push(-e.seekOffset));
  p.api.align(44,'running',99000);
  assert.deepEqual(offsets,[]);
  p.api.align(44,'running',99900);
  p.api.align(3,'running');
  assert.ok(Math.abs(offsets[0]-24.1)<.00001);
  assert.equal(offsets[1],-17);
});
