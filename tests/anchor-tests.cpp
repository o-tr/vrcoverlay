#include "anchor.h"
#include "fiducial.h"
#include "scene-bounds.h"
#include "scene-input.h"
#include "playback-clock.h"
#include <ReadBarcode.h>
#include <BitMatrix.h>
#include <qrcode/QRErrorCorrectionLevel.h>
#include <qrcode/QRWriter.h>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace anchor;
void require(bool condition,const char* message) {
    if(!condition) throw std::runtime_error(message);
}

// Projected marker corners from two independent 1600x1600 SteamVR measurements.
// Per-eye homographies fit 16 measured points (396 px markers inset by 72
// on the 1920x1080 board, under 1 px residual). Evaluate them at 375 px
// markers inset by 60 horizontally, 105 at the top and 165 at the bottom.
// A synthetic renderer sharing Camera::slope would hide a swapped vertical FOV.
void asymmetricProjection() {
    const Stereo cameras{
        Camera::fromOpenVR({{-.035,0,0}},-1.4248,.906243,-1.33185,.967173,1600,1600),
        Camera::fromOpenVR({{ .035,0,0}},-.918893,1.40317,-1.35472,.950045,1600,1600)
    };
    const V2 points[2][4][4]={
        {{{705.2,308.7},{796,295},{797.7,414.1},{708.6,421.2}},
         {{1115.1,246.9},{1260.3,225},{1250.6,377.7},{1109.5,389.1}},
         {{1108.6,411.2},{1249.1,401.5},{1240,545.4},{1103.4,545.7}},
         {{709.1,438.9},{798,432.7},{799.6,546.4},{712.3,546.6}}},
        {{{354.6,295.8},{445.5,282.1},{447.3,401.2},{358.1,408.3}},
         {{765.5,234},{911.2,212.1},{901.1,365},{759.7,376.3}},
         {{758.7,398.4},{899.6,388.7},{890.1,532.5},{753.3,532.7}},
         {{358.7,425.9},{447.6,419.8},{449.3,533.2},{362,533.4}}}
    };
    Observations observations;
    for(int eye=0;eye<2;++eye) for(int corner=0;corner<4;++corner) {
        const std::string url="https://example.org/watch/1";
        Tag tag{corner,438,{},url,boardChecksum(url)};
        for(int k=0;k<4;++k) tag.pixels[k]=points[eye][corner][k];
        observations[eye].push_back(tag);
    }
    auto fit=solve(cameras,observations);
    require(fit && fit->stereo && fit->markers==4 && fit->second==438,"asymmetric projection lock");
    std::cout<<"Asymmetric HMD reprojection RMS="<<fit->rms<<"px width="<<fit->pose.width<<"m\n";
    require(fit->rms<1 && fit->pose.width>7.5 && fit->pose.width<9.5,"wrong asymmetric projection");
    for(auto& tag:observations[1]) for(auto& p:tag.pixels) p.y+=27;
    require(!solve(cameras,observations),"inconsistent direct URL stereo pair accepted");
}

void markerPayloads() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> frame,other;
    directFrame(frame,page,94);
    directFrame(other,"https://www.netflix.com/watch/123",94);
    constexpr int w=frameW,h=frameH;
    auto inverted=frame;
    for(auto& p:inverted) p=255-p;
    const auto raw=ZXing::ReadBarcodes({inverted.data(),w,h,ZXing::ImageFormat::Lum,w},
        ZXing::ReaderOptions().setFormats(ZXing::BarcodeFormat::QRCode).setTryInvert(false));
    require(raw.size()==1 && raw.front().text()=="V9:00094:"+page,"Expected only the center clock QR");
    const auto& pos=raw.front().position();
    require(std::abs(pos[0].x+pos[2].x-w)<4 && std::abs(pos[0].y+pos[2].y-2*clockCenter)<4,
            "URL must be centered");
    unsigned mask=0;
    auto corners=fiducial::find(frame.data(),w,h,w);
    for(auto& tag:corners) {
        require(tag.checksum==boardChecksum(page) && tag.second==-1 && tag.url.empty(),"Wrong marker payload");
        mask|=1u<<tag.corner;
    }
    require(corners.size()==4 && mask==15,"Expected four static corner frames");
    auto moving=scanCorners(frame.data(),w,h,w,page);
    require(moving.size()==4 && std::all_of(moving.begin(),moving.end(),[&](const Tag& tag) {
        return tag.url==page && tag.second==-1;
    }),"Marker-only reacquisition read the clock");
    require(scanCorners(other.data(),w,h,w,page).empty(),"Marker-only reacquisition changed boards");
    auto dim=frame;
    for(auto& p:dim) p/=4;
    require(scanCorners(dim.data(),w,h,w,page).size()==4,"Dim board lost between QR polls");
    auto damaged=frame;
    auto flipCell=[&](int x) {
        const int left=markerMargin+fiducial::offset(x);
        const int top=markerTop+fiducial::offset(0);
        for(int row=0;row<fiducial::cell;++row) for(int col=0;col<fiducial::cell;++col)
            damaged[(top+row)*w+left+col]^=255;
    };
    flipCell(0);
    require(scanCorners(damaged.data(),w,h,w,page).size()==4,"One damaged cell lost a corner");
    flipCell(2);
    require(scanCorners(damaged.data(),w,h,w,page).size()==3,"Double error in one word accepted");
    int rw=w,rh=h;
    auto rotated=frame;
    for(int turn=1;turn<=3;++turn) {
        std::vector<uint8_t> next(rotated.size());
        for(int y=0;y<rh;++y) for(int x=0;x<rw;++x) next[x*rh+rh-1-y]=rotated[y*rw+x];
        rotated.swap(next);
        std::swap(rw,rh);
        const auto rolled=decode(rotated.data(),rw,rh,rw);
        require(rolled.size()==4 && rolled.front().url==page && rolled.front().second==94,
                "Quarter turn lost the clock or a corner");
    }
    auto hidden=frame;
    for(int row=0;row<h;++row) {
        std::fill_n(hidden.data()+row*w+60,w-120,255);
        std::copy_n(other.data()+row*w+60,w-120,frame.data()+row*w+60);
    }
    auto blank=decode(hidden.data(),w,h,w);
    require(blank.size()==4 && blank.front().url.empty(),"Corners alone opened a page");
    auto locked=decode(hidden.data(),w,h,w,page);
    require(locked.size()==4 && locked.front().url==page && locked.front().second==-1,
            "Static markers must keep the lock without reporting time");
    auto changed=decode(hidden.data(),w,h,w,"https://www.netflix.com/watch/123");
    require(changed.size()==4 && changed.front().url.empty(),"Old lock used for another movie");
    require(decode(frame.data(),w,h,w,page).empty(),"Different center and corner checksums accepted");
    auto single=decode(hidden.data(),66,72,w,page);
    require(single.size()==1 && single.front().corner==0 && single.front().second==-1,
            "Single corner incorrectly reported a time");
}

void layoutPositions() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> frame;
    directFrame(frame,page,94);
    auto tags=decode(frame.data(),frameW,frameH,frameW);
    require(tags.size()==4,"layout not decoded");
    for(const auto& tag:tags) {
        require(tag.second==94 && tag.url==page,"wrong payload");
        for(int k=0;k<4;++k) {
            const auto expected=feature(tag.corner,k);
            const auto actual=local(tag.pixels[k].x*boardScale,tag.pixels[k].y*boardScale);
            require(std::hypot(expected.x-actual.x,expected.y-actual.y)*W<6,"marker geometry differs from the movie");
        }
    }
}

// Typical player UI: a dimmed picture, title, control bar and center button.
struct PlayerUi { const char* name; double dim; int level; double bar,title,icon; };
std::vector<uint8_t> cover(std::vector<uint8_t> frame,const PlayerUi& ui) {
    constexpr int w=frameW,h=frameH;
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        double v=std::lerp(double(frame[y*w+x]),double(ui.level),ui.dim);
        if((y+.5)/h>1-ui.bar) v=x/3%5==0?220:30;
        if((y+.5)/h<ui.title) v=x<125 && x/2%2?230:30;
        const double dx=x-w/2.,dy=y-h/2.;
        if(std::hypot(dx,dy)<ui.icon*h/2) v=235;
        frame[y*w+x]=uint8_t(v+.5);
    }
    return frame;
}

void movieFrames() {
    const std::string a="https://www.netflix.com/watch/123",b="https://www.netflix.com/watch/456";
    const DirectMovie first(a),second(b);
    std::vector<uint8_t> frame,expected;
    for(int t:{0,59,60,3599,3600,86399,0}) {
        first.render(frame,t);
        directFrame(expected,a,t);
        require(frame==expected,"previous frame leaked into movie");
        second.render(frame,t);
        const auto tags=decode(frame.data(),frameW,frameH,frameW);
        require(tags.size()==4 && tags.front().url==b && tags.front().second==t,"movie URL or clock changed");
    }
}

// Covered centers must not turn a moving clock into a pause.
void centerClock() {
    const std::string page="https://www.netflix.com/watch/81756595";
    DirectMovie movie(page);
    std::vector<uint8_t> first,next;
    movie.render(first,94);
    movie.render(next,95);
    constexpr int w=frameW,h=frameH;
    for(int row=0;row<h;++row) {
        for(int x:{0,w-60})
            require(std::equal(first.data()+row*w+x,first.data()+row*w+x+60,next.data()+row*w+x),
                    "Static marker changed");
        std::fill_n(next.data()+row*w+60,w-120,255);
    }
    auto locked=decodeDimmed(next.data(),w,h,w,page);
    require(locked.size()==4 && locked.front().url==page && locked.front().second==-1,
            "Covered center should preserve pose without reporting time");
    auto other=decode(next.data(),w,h,w,"https://www.netflix.com/watch/123");
    require(other.size()==4 && other.front().url.empty(),"Wrong lock for static markers");
    PlaybackClock clock;
    clock.read(93,1000);
    clock.read(94,2000);
    clock.read(locked.front().second,4000);
    require(clock.target(5000).motion==Motion::coast && clock.target(22001).seconds<0,
            "Static markers must not freeze or indefinitely extend synchronization");
    movie.render(next,110);
    auto recovered=decode(next.data(),w,h,w,page);
    require(recovered.size()==4 && recovered.front().second==110,"Center clock did not recover");
    int only=-1;
    require(decodeDimmed(next.data()+60,w-120,h,w,page,{},&only).empty() && only==110,
            "isolated center did not report time independently of position");
    require(decodeDimmed(next.data()+60,w-120,h,w,{}, {},&only).empty() && only<0,
            "center without a lock started a movie");
    require(decodeDimmed(next.data()+60,w-120,h,w,"https://example.org/other",{},&only).empty() && only<0,
            "center for a different movie updated the clock");
}

// Every permitted URL length must leave the center readable next to the markers.
void urlLengths() {
    for(size_t length:{20,26,27,42,43,62,63,84,85,106,107,110}) {
        std::string page="https://example.org/";
        page.resize(length,'a');
        std::vector<uint8_t> frame;
        const DirectMovie movie(page);
        for(int second:{0,9,10,99,100,999,1000,9999,10000,32109,76543,12345,86399}) {
            movie.render(frame,second);
            require(frame.size()==256*144,"Unexpected movie dimensions");
            // Compare each pixel of the optimized clock to an independently encoded symbol.
            char prefix[10];
            std::snprintf(prefix,sizeof prefix,"V9:%05d:",second);
            const auto qr=ZXing::QRCode::Writer().setMaskPattern(3)
                .setErrorCorrectionLevel(ZXing::QRCode::ErrorCorrectionLevel::Low)
                .setMargin(0).encode(prefix+page,0,0);
            const int n=qr.width(),left=128-n-1,top=clockCenter-n-1;
            for(int y=0;y<2*n;++y) for(int x=0;x<2*n;++x)
                require(frame[(top+y)*frameW+left+x]==(qr.get(x/2,y/2)?255:0),
                        "Clock digit changes differ from a fresh QR");
        }
        auto tags=decode(frame.data(),frameW,frameH,frameW);
        require(tags.size()==4 && tags.front().url==page && tags.front().second==86399,
                "URL length breaks the center clock");
    }
}

void playbackClock() {
    PlaybackClock sparse;
    sparse.read(10,1000);
    sparse.read(11,1900);
    sparse.read(11,2800);
    require(sparse.target(2800).motion!=Motion::paused,"One repeated poll paused playback");
    sparse.read(11,3700);
    require(sparse.target(3700).motion==Motion::paused,"Sparse polls failed to detect a pause");
    sparse.read(12,4600);
    require(sparse.target(4600).motion==Motion::running,"Sparse polls failed to detect a resume");
    require(!sparse.pollDue(5400,4600) && sparse.pollDue(5500,4600),"Steady tracking polled too often");
    sparse.read(44,5500);
    require(!sparse.pollDue(5550,5500) && sparse.pollDue(5620,5500),"Missed the first tick after a jump");
    auto occluded=sparse;
    require(!occluded.pollDue(6030,5620) && occluded.pollDue(6520,5620),"Lost center kept fast polling");
    sparse.read(45,5620);
    require(sparse.target(5630,true).motion==Motion::running && !sparse.pollDue(5740,5620),
            "Did not resume sparse polls after a seek");
    PlaybackClock slow;
    slow.read(10,1000,3500);
    require(!slow.pollDue(1249,1000,3500,250) && slow.pollDue(1250,1000,3500,250),
            "Seek polling ignored its custom interval");
    require(slow.pollDue(1800,1000,3500,800) && !slow.pollDue(2600,1800,3500,800),
            "A long seek poll was skipped or kept scanning an occluded clock");
    slow.read(14,4550,3500);
    require(slow.target(4550).motion==Motion::running && !slow.pollDue(8049,4550,3500) &&
            slow.pollDue(8050,4550,3500),"Long custom clock interval broke tracking");
    slow.read(14,8100,3500);
    require(slow.target(8100).motion!=Motion::paused,"One slow sample caused a pause");
    slow.read(14,11700,3500);
    require(slow.target(11700).motion==Motion::paused,"Slow polls failed to detect pause");
    slow.read(18,15250,3500);
    require(slow.target(15250).motion==Motion::running,"Slow polls failed to resume playback");

    PlaybackClock stopped;
    stopped.read(11,1900);
    stopped.read(12,2000);
    stopped.read(12,3000);
    const auto late=stopped.target(3200);
    require(late.motion!=Motion::paused,"missing observations counted as a pause");
    require(late.seconds>13 && late.freshQr()==12,"fractional prediction became a new QR");
    stopped.read(12,3249);
    require(stopped.target(3249).motion!=Motion::paused,"normal tick jitter counted as a pause");
    stopped.read(12,3250);
    require(stopped.target(3250).motion==Motion::paused &&
            stopped.target(3250).freshQr()==late.freshQr(),"frozen QR did not pause in place");
    require(stopped.target(3900).freshQr()<0,"stale pause counted as a fresh marker");
    stopped.read(13,3400);
    require(stopped.target(3400).motion==Motion::running,"next fresh tick did not resume playback");
    require(stopped.target(8000).motion==Motion::coast && stopped.target(8000).freshQr()<0,
            "no fresh QR after resume counted as a pause");

    PlaybackClock c;
    require(c.target(5000).seconds==-1,"time without QR");
    c.read(435,5000);
    require(c.target(5100).seconds<0,"whole-second seek immediately after relocking");
    require(c.target(7200).seconds==435,"guessed playback from a single still image");
    c.read(436,6000);
    c.read(438,7300);
    require(std::abs(c.target(10500).seconds-441.35)<0.001 && c.target(10500).motion==Motion::coast &&
            c.target(10500).observationAgeMs==3200,
            "loading delay not compensated");
    require(c.target(27301).seconds==-1,"stale board still triggering seeks");
    c.read(438,8300);
    c.read(438,9300);
    require(c.target(11300).seconds==438 && c.target(11300).motion==Motion::paused,"paused board advanced");
    c.read(29,9400);
    require(c.target(10700).seconds==29,"backward seek incorrectly extrapolated");
    c.read(30,10400);
    c.read(500,9800);
    require(std::abs(c.target(11600).seconds-31.7)<.001,"late sample overwrote new time");
    c.read(400,11700);
    require(c.target(13700).seconds==400,"large discontinuity treated as playback");
    c.read(401,14000);
    require(c.target(16000).seconds==401,"clock advanced through a long observation gap");
    c.read(402,15000);
    c.read(44,15200);
    require(c.target(15400).seconds<0,"premature whole-second seek on jump");
    c.read(44,15800);
    require(std::abs(c.target(15800).seconds-44.8)<.001,"scrub dwell ignored");
    require(c.target(15800,true).seconds<0,"sought from a guess despite a continuous clock feed");
    PlaybackClock jump;
    jump.read(23,1000);jump.read(24,2000);
    jump.read(50,2150);
    for(int i=1;i<=6;++i) jump.read(50,2150+100*i);
    require(jump.target(2750,true).seconds<0,"used an early timestamp after a seek");
    jump.read(50,2850);
    require(std::abs(jump.target(2850,true).seconds-50.85)<.001,
            "repeated timestamps did not bound a large seek");
    jump.read(51,2950);
    require(std::abs(jump.target(3000,true).seconds-51.1)<.001,"did not refine the seek on the next edge");
    c.read(45,15900);
    require(std::abs(c.target(16000).seconds-45.15)<.001,"scrub phase was not reacquired");
    require(std::abs(c.target(16000,true).seconds-45.15)<.001,"missed a continuous clock transition");
    c.read(2,19900);
    require(c.target(20550).seconds<0,"seek on a delayed whole second after signal loss");
    c.read(3,20100);
    require(std::abs(c.target(20560).seconds-3.56)<.001,"lost phase after scene reacquisition");

    PlaybackClock covered;
    covered.read(1,1900); covered.read(2,2100);
    covered.read(7,7530);
    require(covered.target(10600).motion==Motion::coast &&
            std::abs(covered.target(10600).seconds-10.6)<.001,"a matching glimpse reset the clock");
    covered.read(60,11400);
    require(covered.target(12600).seconds==60 && covered.target(14900).seconds<0,
            "a single seek signal rewound playback after losing the clock");

    // Verify the reconstructed fraction against a separately generated clock.
    for(auto interval:{70,130,250}) {
        double worst=0;
        for(int start=0;start<1000;start+=31) {
            PlaybackClock running;
            for(int ms=start;ms<18000;ms+=interval) {
                running.read(94+ms/1000,100000+ms);
                if(ms<1500) continue;
                const int delay=(ms*17)%273;
                const auto prediction=running.target(100000+ms+delay);
                const auto err=std::abs(prediction.seconds-(94+(ms+delay)/1000.0));
                worst=std::max(worst,err);
                require(prediction.motion==Motion::running && err<=interval*.0005+.00001,
                        "incorrect subsecond timing after repeated reads");
            }
        }
        std::cout<<"Clock interval="<<interval<<"ms worst="<<1000*worst<<"ms\n";
    }

    // Start each scrub at a different fraction. A late scene frame can
    // still show 2 when the current target is already past 3.
    int trials=0,maxWait=0;
    double worst=0;
    for(int phase=0;phase<1000;phase+=10) for(int delay:{30,140,270,410,600}) {
        PlaybackClock scrub;
        scrub.read(25,5000); scrub.read(26,6000);
        int captured=0;
        for(int t=0;t<1000;t+=5) {
            if(t==captured+delay) {
                scrub.read(2+(phase+captured)/1000,10000+captured);
                captured+=115;
            }
            const auto target=scrub.target(10000+t);
            if(target.seconds<0 || target.seconds>=20) continue;
            worst=std::max(worst,std::abs(target.seconds-(2+(phase+t)/1000.)));
            maxWait=std::max(maxWait,t);
            ++trials;
            break;
        }
    }
    std::cout<<"Scrubs="<<trials<<" worst="<<1000*worst<<"ms max wait="<<maxWait<<"ms\n";
    require(trials==500 && worst<=.5,"imprecise or missing first target after a scrub");

    PlaybackClock feature;
    worst=0;
    int samples=0;
    // Run a 2 h 24 min 39 s timeline with variable polling and missed frames.
    for(int t=0;t<8679000;t+=samples%397==0?1720:65+(samples*17)%76) {
        feature.read(t/1000,100000+t);
        ++samples;
        if(t<2000) continue;
        auto target=feature.target(100000+t+120);
        worst=std::max(worst,std::abs(target.seconds-(t+120)/1000.));
    }
    std::cout<<"Full-length clock samples="<<samples<<" worst="<<1000*worst<<"ms\n";
    require(worst<=.15,"clock drift across a feature-length timeline");
}

std::vector<uint8_t> render(const Camera& cam,const Pose& pose,const std::vector<uint32_t>& src) {
    std::vector<uint8_t> pixels(cam.width*cam.height,22);
    for(int y=0;y<cam.height;++y) for(int x=0;x<cam.width;++x) {
        auto dir=cam.slope({x+0.5,y+0.5});
        auto d=cam.eye.rotate({dir.x,dir.y,-1});
        auto delta=cam.eye.o-pose.plane.o;
        auto p=delta-d*(dot(delta,pose.plane.z)/dot(d,pose.plane.z));
        int u=int(std::floor(W*(0.5+dot(p,pose.plane.x)/pose.width)));
        int v=int(std::floor(H*0.5-W*dot(p,pose.plane.y)/pose.width));
        if(u>=0 && v>=0 && u<W && v<H) pixels[y*cam.width+x]=uint8_t(src[v*W+u]>>8);
    }
    return pixels;
}

// A 2 px QR module is sampled between texel centers in a video player.
// Check that filtering preserves the clock and the pose for both eyes.
void smallMovieTracking() {
    const std::string page="https://www.netflix.com/watch/81756595";
    constexpr int w=frameW,h=frameH;
    std::vector<uint8_t> grid;
    directFrame(grid,page,48);
    std::vector<uint32_t> image(W*H);
    for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
        const double u=std::clamp((x+.5)*w/W-.5,0.,double(w-1));
        const double v=std::clamp((y+.5)*h/H-.5,0.,double(h-1));
        const int col=std::min(int(u),w-2),row=std::min(int(v),h-2);
        auto p=grid.data()+row*w+col;
        double value=std::lerp(std::lerp(double(p[0]),double(p[1]),u-col),
                               std::lerp(double(p[w]),double(p[w+1]),u-col),v-row);
        image[y*W+x]=0xff000000u|uint32_t(value+.5)*0x010101u;
    }
    Stereo eyes;
    for(int e=0;e<2;++e) {
        eyes[e].eye.o.x=e?.0315:-.0315;
        eyes[e].width=eyes[e].height=1200;
    }
    for(double yaw:{0.,.28}) {
        const Pose pose{{{.05,.03,-1.6},{cos(yaw),0,-sin(yaw)},{0,1,0},{sin(yaw),0,cos(yaw)}},1.6};
        Observations obs;
        for(int e=0;e<2;++e) {
            auto raw=render(eyes[e],pose,image);
            obs[e]=decodeDimmed(raw.data(),1200,1200,1200);
            require(obs[e].size()>=2 && obs[e].front().url==page && obs[e].front().second==48,
                    "Filtered 2 px clock not detected");
            auto tracked=readCorners(raw.data(),1200,eyes[e],{},pose,page);
            require(tracked.size()>=3 && tracked.front().second==-1 && tracked.front().url==page,
                    "projected corners lost or supplied a clock");
            require(readCorners(raw.data(),1200,eyes[e],{},pose,"https://example.org/other").empty(),
                    "accepted a different movie in a corner search");
            require(readCorners(raw.data(),1200,eyes[e],{},pose,{}).empty(),
                    "corner-only search accepted an unknown page");
        }
        auto fit=solve(eyes,obs);
        require(fit && fit->second==48 && norm(fit->pose.plane.o-pose.plane.o)<.1,
                "Filtered 2 px board pose");
        double worst=0;
        for(auto eye:eyes) {
            eye.eye.o=eye.eye.o+V3{.25,.05,.1};
            for(V2 edge:{V2{-.5,.28125},V2{.5,.28125},V2{-.5,-.28125},V2{.5,-.28125}}) {
                auto p=eye.project(pose.point(edge)),q=eye.project(fit->pose.point(edge));
                worst=std::max(worst,std::hypot(p.x-q.x,p.y-q.y));
            }
        }
        std::cout<<"Filtered 2px worst after translation="<<worst<<"px\n";
        require(worst<1,"filtered 2 px screen shifted after translation");
        for(auto& tag:obs[0]) {tag.second=-1;tag.url.clear();}
        fit=solve(eyes,obs);
        require(fit && fit->url==page && fit->second==48,"Center in one eye must supply the clock");
    }
}

void playerOverlay() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> clean;
    directFrame(clean,page,3723);
    Camera cam;
    cam.width=1600;cam.height=900;cam.top=-.5625;cam.bottom=.5625;
    const Transform head{{.3,1.6,.2},{cos(.2),0,-sin(.2)},{0,1,0},{sin(.2),0,cos(.2)}};
    for(const PlayerUi& ui:{PlayerUi{"dimmed",.75,0,0,0,0},{"very dark",.88,0,0,0,0},{"grey veil",.8,128,0,0,0},
                            {"controls",.5,0,.14,.09,0},{"dark controls",.75,0,.14,.09,0}}) {
        const auto covered=cover(clean,ui);
        std::vector<uint32_t> image(W*H,0xff000000u);
        for(int y=0;y<H;++y) for(int x=0;x<W;++x)
            image[y*W+x]=0xff000000u|covered[y*frameH/H*frameW+x*frameW/W]*0x010101u;
        for(double width:{1.0,.6}) for(double yaw:{0.,.3}) {
            const Pose pose{{{.05,.03,-1},{cos(yaw),0,-sin(yaw)},{0,1,0},{sin(yaw),0,cos(yaw)}},width};
            // The render function fills the surroundings with one dark value.
            // Real worlds are often much brighter than a dimmed picture.
            auto raw=render(cam,pose,image);
            for(int row=0;row<cam.height;++row) for(int col=0;col<cam.width;++col) {
                const auto dir=cam.slope({col+.5,row+.5});
                const double k=dot(pose.plane.o,pose.plane.z)/dot(V3{dir.x,dir.y,-1},pose.plane.z);
                const auto p=V3{dir.x,dir.y,-1}*k-pose.plane.o;
                if(std::abs(dot(p,pose.plane.x))>.5*width+.002 || std::abs(dot(p,pose.plane.y))>.28125*width+.002)
                    raw[row*cam.width+col]=uint8_t(150+(col/40+row/30)%4*30);
            }
            const auto tags=decodeDimmed(raw.data(),cam.width,cam.height,cam.width);
            const auto region=boardRegion(cam,head,{head*pose.plane,pose.width});
            require(region.has_value(),"visible board has no search region");
            const auto cropped=decodeDimmed(raw.data(),cam.width,cam.height,cam.width,page,region);
            std::cout<<"Player UI "<<ui.name<<" width="<<width<<" yaw="<<yaw<<" tags="<<tags.size()
                     <<" cropped="<<cropped.size()<<" url="<<(!tags.empty() && tags.front().url==page)<<std::endl;
            require(tags.size()>=2 && tags.front().url==page && cropped.size()>=2,"player UI hides the board");
            const auto fit=solve({cam,Camera{}},{cropped,Tags{}},pose.width);
            require(fit && fit->second==3723,"no pose under player UI");
            for(auto corner:{V2{-.5,.28125},V2{.5,.28125},V2{.5,-.28125},V2{-.5,-.28125}}) {
                const auto p=cam.project(pose.point(corner)),q=cam.project(fit->pose.point(corner));
                require(std::hypot(p.x-q.x,p.y-q.y)<8,"wrong pose under player UI");
            }
        }
    }
    const Pose behind{{{0,0,2}},1};
    require(!boardRegion(cam,Transform{},behind),"region for a board behind the viewer");
    const std::vector<uint8_t> wall(640*360,90);
    require(decodeDimmed(wall.data(),640,360,640).empty(),"QR found on an empty wall");
}

// The board moved since the last pose and one marker is left where it was.
void movedBoard() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> movie;
    directFrame(movie,page,94);
    constexpr int w=1920,h=1080,bw=800,bh=450,x0=200,y0=150;
    std::vector<uint8_t> image(w*h,90);
    for(int y=0;y<bh;++y) for(int x=0;x<bw;++x)
        image[(y0+250+y)*w+x0+450+x]=movie[y*frameH/bh*frameW+x*frameW/bw];
    const Region old{x0-120,y0-67,1040,585};
    require(decodeDimmed(image.data()+old.y*w+old.x,old.width,old.height,w,page).size()==1,
            "expected a single marker at the old place");
    require(decodeDimmed(image.data(),w,h,w,page,old).size()==4,"moved board not searched for");
}

void sceneBounds() {
    using scene_feed::Bounds;
    Bounds::Edges left{},right{};
    require(Bounds::extent(4000,2500,left,right)==2500,"black frame changed view");
    left.fill(4000);
    require(Bounds::extent(4000,2500,left,right)==4000,"ignored content beyond crop");
    left.fill(1985);
    right.fill(1985);
    require(Bounds::extent(4000,4000,left,right)==1985,"common cutoff ignored");
    right.fill(1984);
    require(Bounds::extent(4000,4000,left,right)==4000,"different eye cutoffs caused a crop");
    for(unsigned i=0;i<left.size();++i) left[i]=right[i]=1984-i;
    require(Bounds::extent(4000,4000,left,right)==4000,"curved mask caused a crop");
    left.fill(0);right.fill(0);
    left[2]=right[2]=1984;
    require(Bounds::extent(4000,4000,left,right)==4000,"isolated bright point caused a crop");

    // In symmetric optics, resizing a head-on screen can be mistaken for
    // moving it further away. The last reliable pose breaks that tie.
    const Bounds full{2100,2500},scaled{1680,2000};
    const std::string url="https://example.org/movie";
    Stereo cameras;
    const Transform head{{.4,1.6,.2}};
    const Pose world{{{.6,1.5,-2.4}},2.2};
    for(const auto actual:{full,scaled}) {
        Observations obs;
        for(int i=0;i<2;++i) {
            auto& cam=cameras[i];
            cam.eye.o.x=i?.032:-.032;
            cam.width=1260;
            cam.height=1500;
            for(int j=0;j<4;++j) {
                Tag tag{j,14,{},url,boardChecksum(url)};
                for(int k=0;k<4;++k) {
                    auto p=cam.project(head.unrotate(world.point(feature(j,k))-head.o));
                    tag.pixels[k]={p.x*actual.width/full.width,p.y*actual.height/full.height};
                }
                obs[i].push_back(tag);
            }
        }
        auto pick=[&](Bounds hint){return scene_feed::calibratedView(full,hint,cameras,obs,head,&world);};
        require(pick(scaled)==actual,"resolution change displaced front-facing screen");
        require(!pick({0,0}) && !pick({full.width+1,full.height}),"invalid bounds accepted");
        for(auto& eye:obs) eye.resize(1);
        require(!pick(scaled),"one marker changed the viewport");
    }
}

void inputInterruptions() {
    using namespace scene_feed;
    constexpr Millis start=10000;
    RenderDemand render;
    for(auto t=start;t<start+20000;t+=1100) {
        require(!render.update(t,false,true),"new idle scan forced rendering");
        require(!render.update(t+100,true,true),"healthy idle scan forced rendering");
    }
    constexpr auto gap=start+21000, request=gap+RenderDemand::delay+1;
    require(!render.update(gap,false,false),"first missed frame forced rendering");
    require(!render.update(request-1,false,false),"transient gap forced rendering");
    require(render.update(request,false,false),"direct mode did not request rendering");
    require(render.update(request+16,true,false),"dropped request immediately after recovery");
    require(render.update(request+1000,true,false),"active stream oscillated");
    auto check=request+RenderDemand::recheck+1;
    require(!render.update(check,true,false),"never rechecked normal rendering");
    require(!render.update(check+16,false,false) && !render.update(check+32,true,false),
            "did not return to normal rendering");
    auto idle=check+5000;
    require(!render.update(idle,false,true) && render.update(idle+400,false,true),
            "idle scan could not wake direct mode");
    require(!render.update(idle+500,true,true),"held render request between idle scans");
    auto fail=idle+1500;
    require(!render.update(fail,false,false) && render.update(fail+400,false,false),
            "second interruption did not recover");
    fail+=400+timeout+1;
    require(!render.update(fail,false,false),"ineffective request never expired");
    require(!render.update(fail+RenderDemand::retry-1,false,false),"no failure backoff");
    require(!render.update(fail+RenderDemand::retry,false,false) &&
            render.update(fail+RenderDemand::retry+400,false,false),"failed request never retried");
    render.failed(fail+RenderDemand::retry+401);
    require(!render.active(),"partial acquisition left rendering active");
    require(inputState(start,0,true,true)==InputState::waiting,"no frame became a lock");
    require(inputState(start+timeout,start,true,true)==InputState::live,"normal pair timed out early");
    require(inputState(start+timeout+1,start,true,true)==InputState::holding,"short gap hid the anchor");
    require(inputState(start+4000,start+3995,true,true)==InputState::live,"fresh input did not recover");
    require(inputState(start+4000,start,false,true)==InputState::lost,"kept a disconnected source");
    require(inputState(start+4000,start,true,false)==InputState::lost,"showed a stale candidate");
    require(inputState(start+holdLimit,start,true,true)==InputState::holding,"hold ended too soon");
    require(inputState(start+holdLimit+1,start,true,true)==InputState::lost,"stale anchor never expired");
    require(inputState(start+holdLimit+1,start,true,true,20000)==InputState::holding &&
            inputState(start+3001,start,true,true,3000)==InputState::lost,"custom hold ignored");
    require(!recent(start,start+1,timeout),"future sample treated as current");
}

void motionForecast() {
    BoardMotion motion;
    auto pose=[](double x,double yaw=0.) {
        return Pose{{{x,1.4,-2},{cos(yaw),0,-sin(yaw)},{0,1,0},{sin(yaw),0,cos(yaw)}},2.8};
    };
    require(!motion.predict(pose(0),1000,22),"first sample extrapolated");
    require(!motion.predict(pose(.01),1010,22),"single movement extrapolated");
    auto predicted=motion.predict(pose(.02),1020,22);
    require(predicted && std::abs(predicted->plane.o.x-.042)<1e-9,"constant motion lagged");
    BoardMotion repeated;
    repeated.predict(pose(0),1000,10);
    repeated.predict(pose(.03),1030,10);
    repeated.predict(pose(.03),1040,10);
    repeated.predict(pose(.03),1050,10);
    auto next=repeated.predict(pose(.06),1060,10);
    auto duplicate=repeated.predict(pose(.06),1070,10);
    require(next && duplicate && std::abs(next->plane.o.x-.07)<1e-8 &&
            std::abs(duplicate->plane.o.x-.08)<1e-8,"repeated frames broke motion");
    require(!repeated.predict(pose(.06),1090,10),"motion continued after missed update");
    require(!motion.predict(pose(.01),1030,22),"overshot reversal");
    require(!motion.predict(pose(.01),1040,22),"overshot stop");
    require(!motion.predict(pose(.0104),1050,22),"amplified jitter");
    require(!motion.predict(pose(1),1060,22),"extrapolated teleport");
    require(!motion.predict(pose(1.02),1070,22),"reused velocity after jump");
    require(!motion.predict(pose(1.04),1200,22),"reused velocity after gap");
    motion.predict(pose(1.09,.01),1210,200);
    auto turn=motion.predict(pose(1.14,.02),1220,200);
    require(turn && norm(turn->plane.o-pose(1.14).plane.o)<=.035*turn->width+1e-8 &&
            turn->plane.z.x>.03 && turn->plane.z.x<.061 &&
            std::abs(dot(turn->plane.z,turn->plane.x))<1e-9,"unbounded or skewed forecast");
}

void screenStability() {
    for(double width:{1.6,7.96209,15.}) {
        auto pose=[=](double dx,double yaw=0.,double dy=0.) {
            return Pose{{{dx*width,1.6+dy*width,-1.2*width},
                         {cos(yaw),0,-sin(yaw)},{0,1,0},{sin(yaw),0,cos(yaw)}},width};
        };
        const auto base=pose(0);
        BoardMotion motion;
        BoardStability stability;
        int forecasts=0;
        double now=1000;
        // Slight capture-pose skew during head motion can look like a
        // consistent translation for a few frames, even at very low RMS.
        for(int i=0;i<300;++i) {
            now+=i%3==0?22:14;
            const double angle=.06*sin(.028*i);
            Transform head{{0,1.6,0},{cos(angle),0,-sin(angle)},{0,1,0},{sin(angle),0,cos(angle)}};
            auto sample=pose(.0024*sin(.45*i),.0058*cos(.36*i),.0015*sin(.53*i));
            if(i%50==1 && std::abs(cos(.028*i))>.7) sample=pose(.005,.009);
            auto next=motion.predict(sample,now,18);
            if(next) ++forecasts;
            require(!stability.select(base,sample,next,now,head),"Stationary screen moved with head jitter");
        }
        require(forecasts>0,"No spurious forecasts exercised");
        std::cout<<"Stationary width="<<width<<"m suppressed forecasts="<<forecasts<<"/300\n";
        auto locked=base;
        motion={};
        for(int i=0;i<22;++i) {
            now+=16;
            auto sample=pose(.002*i);
            auto next=motion.predict(sample,now,16);
            auto result=stability.select(locked,sample,next,now,{});
            if(result) locked=result->measured;
            if(i>=2) require(result && result->forecast &&
                norm(result->forecast->plane.o-pose(.002*(i+1)).plane.o)<1e-8,
                "Steady walking incurred extra smoothing latency");
        }
        now+=16;
        // Last step slows enough that the velocity estimate is discarded.
        auto stop=pose(.0428);
        auto finalStep=stability.select(locked,stop,motion.predict(stop,now,16),now,{});
        require(finalStep && !finalStep->forecast && norm(finalStep->measured.plane.o-stop.plane.o)<1e-9,
                "Dead band pinned the last partial step");
        locked=finalStep->measured;
        now+=16;
        require(!stability.select(locked,locked,motion.predict(locked,now,16),now,{}),
                "Position changed at rest");
        now+=16;
        auto rest=stability.select(locked,pose(.043),{},now,{});
        require(rest && !rest->forecast && norm(rest->measured.plane.o-pose(.043).plane.o)<1e-9,
                "Duplicate frames pinned the last small step");
        locked=rest->measured;
        now+=65;
        require(!stability.select(locked,pose(.042),pose(.041),now,{}),"Movement grace never expired");
        auto jump=pose(.6,.18);
        auto result=stability.select(locked,jump,{},now+16,{});
        require(result && !result->forecast && norm(result->measured.plane.o-jump.plane.o)<1e-9,
                "Teleport was smoothed");
        // An isolated disturbance is rejected. Sustained small changes in
        // both translation and rotation must eventually move the screen.
        stability={};
        require(!stability.select(base,pose(.006,.012),{},1000,{}),"Small outlier moved screen");
        require(!stability.select(base,base,{},1020,{}),"Outlier changed next position");
        locked=base;
        for(int i=1;i<=80;++i) {
            auto slow=pose(i*.0003,i*.00055);
            auto step=stability.select(locked,slow,{},1020+20*i,{});
            if(step) locked=step->measured;
            require(norm(locked.plane.o-slow.plane.o)<.004*width &&
                    norm(locked.plane.z-slow.plane.z)<.008,"Slow movement was lost");
            require(std::abs(dot(locked.plane.x,locked.plane.z))<1e-9 &&
                    std::abs(norm(locked.plane.y)-1)<1e-9,"Blended frame was skewed");
        }
    }
}

// The first capture has a center and one corner. All later views have
// one corner apiece. The rays must be transformed with each capture pose.
void continuousTracking() {
    const std::string page="https://example.org/watch/1234";
    Stereo eyes;
    for(int i=0;i<2;++i) {
        eyes[i].eye.o.x=i?.0315:-.0315;
        eyes[i].width=eyes[i].height=1536;
    }
    const Pose world{{{.1,1.55,-2.4},{cos(.2),0,-sin(.2)},{0,1,0},{sin(.2),0,cos(.2)}},2.7};
    auto head=[](double turn) {
        return Transform{{turn*.12,1.62,-.08},{cos(turn),0,-sin(turn)},{0,1,0},{sin(turn),0,cos(turn)}};
    };
    auto capture=[&](const Transform& h,const Pose& pose,int id,bool center=false) {
        Observations obs;
        for(int i=0;i<2;++i) {
            Tag t{id,center?35:-1,{},center?page:"",boardChecksum(page)};
            for(int k=0;k<4;++k) {
                auto p=h.unrotate(pose.point(feature(id,k))-h.o);
                t.pixels[k]=eyes[i].project(p);
            }
            obs[i].push_back(t);
        }
        return obs;
    };
    BoardVisibility visibility{1000};
    require(!visibility.expired(3999,3000) && visibility.expired(4000,3000) &&
            !visibility.expired(12000,12000),"Custom marker lifetime ignored");
    require(!visibility.expired(10999),"short occlusion lost the anchor");
    require(visibility.expired(11000),"missing QR did not expire without new frames");
    visibility.observe(10000,page,capture(head(0),world,0,true),false);
    require(!visibility.expired(19999),"one visible marker lost the anchor");
    visibility.observe(16000,page,{},true);
    require(!visibility.expired(25999),"known center did not renew the anchor");
    visibility.observe(11000,page,{},true);
    require(!visibility.expired(25999),"old input shortened the timeout");
    visibility.observe(22000,page,capture(head(0),world,2),false);
    visibility.observe(23000,"https://example.org/watch/4321",capture(head(0),world,1,true),false);
    require(visibility.expired(26000),"unmatched markers kept an old anchor alive");
    CornerHistory track;
    auto right=head(-.28),left=head(.31);
    auto first=capture(right,world,2,true);
    auto next=capture(left,world,3);
    require(!track.observe(eyes,right,first,1000),"one marker opened a new screen");
    auto fit=track.observe(eyes,left,next,1080);
    require(fit && fit->markers==2 && fit->second==-1 && fit->url==page &&
            norm(fit->pose.plane.o-world.plane.o)<.0001,"temporal stereo lock failed");
    CornerHistory partial;
    auto monocular=next;
    monocular[0].clear();
    require(!partial.observe(eyes,right,first,1000),"opened on one stereo marker");
    auto combined=partial.observe(eyes,left,monocular,1100);
    require(combined && combined->stereo && combined->markers==2 && combined->second==-1 &&
            norm(combined->pose.plane.o-world.plane.o)<.0001,"discarded depth from the preceding stereo pair");
    const auto tick=partial.clockSample();
    require(tick && tick->time==1000 && tick->second==35,"first clock replayed at a later time");
    partial.observe(eyes,left,monocular,1500);
    require(!partial.clockSample(),"clock survived expired observations");
    require(!track.observe(eyes,right,first,1020),"stale capture updated the track");
    double worst=0;
    for(int i=0;i<120;++i) {
        const auto h=head(.38*std::sin(.4*i));
        auto obs=capture(h,world,h.z.x>0?0:1);
        obs[i%2].clear();
        auto result=track.observe(eyes,h,obs,1100+16*i,&world);
        require(result && result->second<0 && result->markers>=1,"one-eye history dropped");
        worst=std::max(worst,norm(result->pose.plane.o-world.plane.o));
    }
    require(worst<1e-6,"head motion moved the world anchor");
    // A fresh complete frame takes priority even when a small translation
    // would still fit the reprojection tolerance of the old pose.
    auto shifted=world;
    shifted.plane.o.x+=.006;
    auto stereo=capture(right,shifted,0,true);
    auto other=capture(right,shifted,1,true);
    for(int i=0;i<2;++i) stereo[i].push_back(other[i].front());
    auto update=track.observe(eyes,right,stereo,3020,&world);
    require(update && norm(update->pose.plane.o-shifted.plane.o)<.0001,"fresh pose averaged with history");
    auto moved=world;
    moved.plane.o=moved.plane.o+V3{.18,-.09,-.15};
    auto single=capture(right,moved,1,true);
    single[0].clear();
    auto corrected=track.observe(eyes,right,single,3600,&world);
    require(corrected && corrected->markers==1 && norm(corrected->pose.plane.o-moved.plane.o)<.001 &&
            dot(corrected->pose.plane.z,world.plane.z)>.999999 && corrected->pose.width==world.width,
            "single marker did not recover translation at fixed size/orientation");
    single[1][0].pixels[2].x+=49;
    require(!track.observe(eyes,right,single,3700,&world),"warped single marker moved the screen");
    CornerHistory expired;
    expired.observe(eyes,right,first,1000);
    require(!expired.observe(eyes,left,next,1800),"expired corner used to start playback");
    CornerHistory mixed;
    mixed.observe(eyes,right,first,1000);
    for(auto& eye:next) eye[0].checksum=boardChecksum("https://example.org/watch/555");
    require(!mixed.observe(eyes,left,next,1100),"mixed movies across captures");
    std::cout<<"Head sweep worst displacement="<<worst<<"m\n";
}

int main(int argc,char** argv) try {
    if(argc==6 && std::string(argv[1])=="--url-frames") {
        int start=std::stoi(argv[3]),step=std::stoi(argv[4]),n=std::stoi(argv[5]);
        constexpr int w=frameW,h=frameH;
        require(n>0 && n<=86400 && start>=0 && start<86400 && step>0 &&
                (n-1)<=(86399-start)/step,"Bad frame arguments");
        std::string url=argv[2];
#ifdef _WIN32
        _setmode(_fileno(stdin),_O_BINARY);
#endif
        std::vector<uint8_t> bytes(w*h);
        for(int i=0;i<n;++i) {
            require(fread(bytes.data(),1,bytes.size(),stdin)==bytes.size(),"Short QR movie");
            auto qr=decode(bytes.data(),w,h,w);
            if(qr.size()!=4) std::cerr<<"second="<<start+i*step<<" markers="<<qr.size()<<std::endl;
            require(qr.size()==4,"Not all four markers decoded");
            for(auto& tag:qr) {
                require(tag.url==url && tag.second==start+i*step,"Wrong URL or timestamp");
                const auto center=layout.center(tag.corner);
                const auto a=tag.pixels[0],b=tag.pixels[2];
                require(std::abs((a.x+b.x)*W/(2*w)-center.x)<5 && std::abs((a.y+b.y)*H/(2*h)-center.y)<5,"Wrong marker quadrant");
            }
        }
        require(std::getchar()==EOF,"Unexpected extra frames");
        std::cout<<n<<" QR clocks and "<<n*4<<" markers verified, t="<<start<<".."<<(start+step*(n-1))<<std::endl;
        return 0;
    }
    if(argc!=1) return 2;
    markerPayloads();
    centerClock();
    layoutPositions();
    smallMovieTracking();
    sceneBounds();
    inputInterruptions();
    continuousTracking();
    motionForecast();
    screenStability();
    playerOverlay();
    movedBoard();
    movieFrames();
    urlLengths();
    asymmetricProjection();
    playbackClock();
    const std::string page="https://example.org/watch/1234";
    auto boardPixels=board(3723,page);
    Stereo cams;
    for(int i=0;i<2;++i) {
        cams[i].eye.o.x=i?0.0315:-0.0315;
        cams[i].width=cams[i].height=1536;
        cams[i].left+=i?-0.03:0.03;
        cams[i].right+=i?-0.03:0.03;
    }
    for(double yaw:{0.,0.25,-0.32}) {
        Pose target{{{0.05,-0.07,-2.1},{cos(yaw),0,-sin(yaw)},{0,1,0},{sin(yaw),0,cos(yaw)}},2.72};
        Observations obs;
        for(int e=0;e<2;++e) {
            auto& c=cams[e];
            auto raw=render(c,target,boardPixels);
            obs[e]=decode(raw.data(),c.width,c.height,c.width);
            std::cout<<"eye="<<e<<" decoded="<<obs[e].size()<<std::endl;
            require(obs[e].size()>=3,"too few decoded markers");
        }
        auto result=solve(cams,obs);
        require(result.has_value(),"no stereo pose");
        auto p=result->pose;
        std::cout<<"yaw="<<yaw<<" center error="<<norm(p.plane.o-target.plane.o)
                 <<" width="<<p.width<<" rms="<<result->rms<<std::endl;
        require(norm(p.plane.o-target.plane.o)<0.10,"incorrect range");
        require(dot(p.plane.z,target.plane.z)>0.998,"incorrect rotation");
        require(std::abs(p.width-target.width)<0.12,"incorrect scale");
        require(result->second==3723,"incorrect time");
        auto mono=obs; mono[1].clear();
        require(!solve(cams,mono),"unknown monocular scale accepted");
        auto fallback=solve(cams,mono,target.width);
        require(fallback && norm(fallback->pose.plane.o-target.plane.o)<0.025,"known-width monocular pose");
        for(auto& eye:obs) std::erase_if(eye,[](auto& tag){return tag.corner==1;});
        require(solve(cams,obs).has_value(),"missing corner");
        for(auto& tag:obs[0]) tag.pixels[1].x+=40;
        require(!solve(cams,obs),"inconsistent geometry accepted");
    }
    require(!solve(cams,{}),"empty scene accepted");
    auto direct=board(8678,"https://www.example.org/watch/81756595");
    Pose target{{{0.2,0.1,-2.2},{cos(.25),0,-sin(.25)},{0,1,0},{sin(.25),0,cos(.25)}},2.60};
    Observations both;
    for(int i=0;i<2;++i) {
        auto img=render(cams[i],target,direct);
        both[i]=decode(img.data(),1536,1536,1536);
        require(both[i].size()>=3,"URL board stereo detection failed");
    }
    auto track=solve(cams,both);
    require(track && track->url=="https://www.example.org/watch/81756595" &&
            track->second==8678 && norm(track->pose.plane.o-target.plane.o)<0.1,"URL board pose");
    for(auto& tag:both[0]) tag.url.clear();
    require(solve(cams,both).has_value(),"URL visible in one eye only");
    auto noCenter=both;
    for(auto& tag:noCenter[1]) tag.url.clear();
    require(!solve(cams,noCenter),"New stereo lock without a center URL");
    both[1][0].url="https://www.example.org/watch/77";
    require(!solve(cams,both),"Different movies mixed across eyes");
    {
        Camera tiny=cams[0];
        tiny.width=tiny.height=512;
        tiny.left=-1;tiny.right=1;
        Pose center{{{0.22,0.10,-2.0},{cos(.16),0,-sin(.16)},{0,1,0},{sin(.16),0,cos(.16)}},2.6};
        auto sample=render(tiny,center,board(7,page));
        auto marks=decode(sample.data(),512,512,512);
        std::cout<<"small eye buffer tags="<<marks.size()<<std::endl;
        require(marks.size()>=3,"QR too small for compact eye view");
    }
    std::cout<<"Anchor tests passed\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
