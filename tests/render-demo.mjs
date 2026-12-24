// Render the included silent, seamless sample locally. No downloads.
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {fileURLToPath} from 'node:url';

const W=960,H=540,Y=341,frames=384;
const output=fileURLToPath(new URL('sunset.mp4',import.meta.url));
const encoder=spawn('ffmpeg',['-v','error','-y','-f','rawvideo','-video_size',W+'x'+H,'-pixel_format','rgb24','-framerate','24','-i','pipe:0','-c:v','libx264','-pix_fmt','yuv420p','-crf','17','-preset','fast','-movflags','+faststart',output],{stdio:['pipe','ignore','inherit']});
const done=once(encoder,'exit');
const {sin,cos,exp,abs,pow,min,max,PI,floor,hypot}=Math;
let seed=33;
const random=()=>((seed=Math.imul(seed,1664525)+1013904223>>>0)/4294967296);
const clamp=t=>min(1,max(0,t));
const mix=(a,b,t)=>a.map((v,i)=>v+(b[i]-v)*clamp(t));
const noise=Array.from({length:2048},random);
function wave(x){let t=x-floor(x);return noise[floor(x)&2047]*(1-t)+noise[(floor(x)+1)&2047]*t}
function ridge(x,octaves=8){
  let s=0,k=0.53;
  for(let i=0;i<octaves;i++){s+=k*(wave(x)-0.5);x=x*2.13+41;k*=0.54}
  return s;
}
const sky=Buffer.alloc(W*H*3);
function paint(buf,x,y,r,g,b) {
  let p=(y*W+x)*3;
  buf[p]=min(255,max(0,r));buf[p+1]=min(255,max(0,g));buf[p+2]=min(255,max(0,b));
}
const sx=586,sy=221;
const stops=[[0,29,45,103],[0.31,113,104,183],[0.54,242,124,138],[0.78,255,176,95],[1,255,232,162]];
for(let y=0;y<=Y;++y){
  const i=stops.findIndex(r=>r[0]>=y/Y)||1;
  let a=stops[i-1],b=stops[i];
  const base=mix(a.slice(1),b.slice(1),(y/Y-a[0])/(b[0]-a[0]));
  for(let x=0;x<W;x++){
    const d=hypot(x-sx,y-sy);
    const shade=exp(-d*d/41000);
    const c=mix(mix(base,[255,183,85],shade*0.7),[255,251,196],clamp(67-d)+0.55*exp(-d*d/6400));
    const n=random()*2-1;
    paint(sky,x,y,c[0]+n,c[1]+n,c[2]+n);
  }
}
for(let i=0;i<190;++i) {
  let x=floor(random()*W),y=floor(random()**2*120),s=random()*0.75*(1-y/130);
  let p=(y*W+x)*3;
  paint(sky,x,y,...mix(sky.subarray(p,p+3),[255,249,208],s));
}
for(let i=0;i<18;i++){
  const x0=random()*W,y0=75+random()*160,len=40+random()*245,depth=2+random()*11;
  for(let x=0;x<W;x++){
    const curve=max(0,1-((x-x0)/len)**2);
    const shape=curve*depth*(0.5+ridge(x/52+i*39,5));
    for(let y=floor(y0-shape);y<y0;++y){
      const p=(y*W+x)*3;
      paint(sky,x,y,...mix(sky.subarray(p,p+3),[255,202,159],0.42*curve));
    }
  }
}
for(const [j,col] of [[0,[186,96,126]],[1,[125,78,133]],[2,[71,62,115]],[3,[39,43,84]],[4,[16,27,53]]]){
  const edge=Array(W);
  for(let x=0;x<W;++x){
    const side=abs((x-sx+sin(j*3)*48)/W);
    const h=clamp((side-0.068*j)*3);
    const base=(69-j*18)+h*(70+12*j)+(42+75*h)*ridge((x+740*j)/(100+25*j));
    edge[x]=Y-floor(base);
    const light=exp(-((x-sx)**2)/37000);
    for(let y=max(0,edge[x]);y<=Y;++y) {
      const fog=light*max(0,1-j*0.18)*0.94+max(0,1-(Y-y)*.015)*.16;
      const c=mix(col,[255,177,111],fog);
      paint(sky,x,y,...c);
    }
  }
  if(j>=3) for(let i=0;i<640;i++) {
    const x=floor(random()*W),h=floor((random()**2)*max(0,Y-edge[x])*.23);
    if(h<3)continue;
    for(let dy=0;dy<h;dy++){
      const w=floor(dy*(0.045+random()*0.15));
      for(let u=max(0,x-w);u<=min(W-1,x+w);u++)paint(sky,u,edge[x]-h+dy,...col);
    }
  }
}
const phase=Array.from({length:H},()=>random()*2*PI);
const pulses=Array.from({length:85},()=>[random()*2*PI,random(),random()]);
const flock=Array.from({length:8},(_,i)=>[i*19,abs(i-4)*9+random()*16,6+random()*6,random()*2*PI]);
const out=Buffer.from(sky);
for(let frame=0;frame<frames;frame++){
  const t=frame*2*PI/frames;
  sky.copy(out,0,0,W*Y*3);
  for(let y=Y;y<H;y++){
    const a=(y-Y)/(H-Y),k=phase[y],d=a*a*0.62+a*0.38;
    const line=sin(k+3*t);
    const reflected=min(Y-1,max(1,floor(Y-1-(y-Y)*.89+(0.65+15*d)*line)));
    const scale=0.91-0.41*a;
    for(let x=0;x<W;x++){
      const ripple=sin(x*(.072-.046*a)+k+4*t)+.5*cos(x*.14-k-5*t);
      const u=min(W-1,max(0,floor(x+(5+24*d)*ripple)));
      const p=(reflected*W+u)*3;
      const shine=max(0,1-abs(x-sx-18*ripple)/(4+65*a))*max(0,line+ripple*.43)*145;
      const tint=max(0,ripple+line)*8;
      paint(out,x,y,sky[p]*scale+8+shine+tint,sky[p+1]*scale+8+shine*.72+tint,sky[p+2]*scale+25+shine*.35+tint);
    }
  }
  for(const [p,dx,dy] of pulses) {
    const x=floor(sx+(dx-.5)*(45+150*dy)),y=Y+floor(dy*(H-Y));
    const length=floor((1+5*dy)*max(0,sin(t*6+p)-.2));
    for(let i=-length;i<length;i++)paint(out,x+i,y,255,220,148);
  }
  for(const [dx,dy,len,offset] of flock){
    const x0=(frame/frames*1240-226)+dx,y0=121+dy-30*sin(t)+2*sin(t*12+offset);
    const flap=0.28+0.72*sin(t*12+offset);
    for(let i=-len;i<=len;i+=0.3) {
      const f=abs(i/len),x=Math.round(x0+i),y=Math.round(y0-len*(flap*f+.2*sin(f*PI)));
      if(x>=0 && x<W) {
        paint(out,x,y,31,27,53);
        if(f<.65)paint(out,x,y+1,31,27,53);
      }
    }
  }
  if(!encoder.stdin.write(out)) await once(encoder.stdin,'drain');
}
encoder.stdin.end();
if((await done)[0])process.exitCode=1;
