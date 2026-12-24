#include "anchor.h"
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

// Independent, measured QR corners from the two 1600x1600 SteamVR mirrors.
// A synthetic renderer sharing Camera::slope would hide a swapped vertical FOV.
void asymmetricProjection() {
    const Stereo cameras{
        Camera::fromOpenVR({{-.035,0,0}},-1.4248,.906243,-1.33185,.967173,1600,1600),
        Camera::fromOpenVR({{ .035,0,0}},-.918893,1.40317,-1.35472,.950045,1600,1600)
    };
    const V2 points[2][4][4]={
        {{{708,298},{804,283},{806,410},{711,418}},
         {{1104,236},{1256,212},{1246,373},{1098,386}},
         {{1096,438},{1243,430},{1233,580},{1091,578}},
         {{712,459},{807,454},{808,574},{716,573}}},
        {{{357,285},{454,270},{455,397},{361,405}},
         {{754,223},{907,199},{897,361},{748,373}},
         {{746,425},{893,417},{883,567},{741,565}},
         {{362,447},{457,441},{458,561},{365,559}}}
    };
    Observations observations;
    for(int eye=0;eye<2;++eye) for(int corner=0;corner<4;++corner) {
        const std::string url="https://example.org/watch/1";
        Tag tag{corner,438,{},url,boardChecksum(url)};
        // The measured markers spanned 396 px at 1920x1080. The outer
        // edges are unchanged. Extrapolate only the two inward edges
        // using each measured image's own horizontal and vertical scale.
        const auto& q=points[eye][corner];
        for(int k=0;k<4;++k) {
            auto p=q[k];
            auto extend=[&](V2 other) {
                p.x+=(q[k].x-other.x)*36/396;
                p.y+=(q[k].y-other.y)*36/396;
            };
            if((corner==0 || corner==3)==(k==1 || k==2)) extend(q[k^1]);
            if((corner<2)==(k>=2)) extend(q[k^3]);
            tag.pixels[k]=p;
        }
        observations[eye].push_back(tag);
    }
    auto fit=solve(cameras,observations);
    require(fit && fit->stereo && fit->markers==4 && fit->second==438,"real HMD lock");
    std::cout<<"Asymmetric HMD reprojection RMS="<<fit->rms<<"px width="<<fit->pose.width<<"m\n";
    require(fit->rms<1 && fit->pose.width>7.5 && fit->pose.width<9.5,"wrong asymmetric projection");
    for(auto& tag:observations[1]) for(auto& p:tag.pixels) p.y+=27;
    require(!solve(cameras,observations),"inconsistent direct URL stereo pair accepted");
}

void centerAndClocks() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> frame,other;
    directFrame(frame,page,94);
    directFrame(other,"https://www.netflix.com/watch/123",94);
    constexpr int w=frameW,h=frameH;
    const auto raw=ZXing::ReadBarcodes({frame.data(),w,h,ZXing::ImageFormat::Lum,w},
        ZXing::ReaderOptions().setFormats(ZXing::BarcodeFormat::QRCode));
    int centers=0, mask=0;
    for(const auto& code:raw) {
        if(!code.isValid()) continue;
        auto text=code.text();
        if(text==page) {
            const auto& pos=code.position();
            require(std::abs(pos[0].x+pos[2].x-w)<4 && std::abs(pos[0].y+pos[2].y-(h-markerBottom+markerTop))<4,
                    "URL must be centered");
            ++centers;
        } else {
            for(int i=0;i<4;++i) if(text==markerText(i,94,page))
                mask|=1<<i;
        }
    }
    require(centers==1 && mask==15 && raw.size()==5,"Expected one URL and four clocks");
    auto hidden=frame;
    for(int row=0;row<h;++row) {
        std::fill_n(hidden.data()+row*w+240,544,255);
        std::copy_n(other.data()+row*w+240,544,frame.data()+row*w+240);
    }
    auto blank=decode(hidden.data(),w,h,w);
    require(blank.size()==4 && blank.front().url.empty(),"Corners alone opened a page");
    auto locked=decode(hidden.data(),w,h,w,page);
    require(locked.size()==4 && locked.front().url==page && locked.front().second==94,
            "Corner clocks lost the active page");
    auto changed=decode(hidden.data(),w,h,w,"https://www.netflix.com/watch/123");
    require(changed.size()==4 && changed.front().url.empty(),"Old lock used for another movie");
    require(decode(frame.data(),w,h,w,page).empty(),"Different center and corner clocks accepted");
    auto single=decode(hidden.data(),264,288,w,page);
    require(single.size()==1 && single.front().corner==0 && single.front().second==94,
            "Single visible clock cannot report time");
}

// Movies made before v6 stay on S3 and must keep working.
constexpr int legacyW=888,legacyH=496;
std::vector<uint8_t> legacyFrame(const std::string& url,int second) {
    using namespace ZXing;
    constexpr int w=legacyW,h=legacyH;
    std::vector<uint8_t> pixels(w*h,255);
    auto draw=[&](const std::string& text,QRCode::ErrorCorrectionLevel level,int x,int y,bool center) {
        const auto qr=QRCode::Writer().setErrorCorrectionLevel(level).setMargin(0).encode(text,0,0);
        if(center) {x-=qr.width()*4;y-=qr.height()*4;}
        for(int row=0;row<qr.height()*8;++row) for(int col=0;col<qr.width()*8;++col)
            if(qr.get(col/8,row/8)) pixels[(y+row)*w+x+col]=0;
    };
    for(int i=0;i<4;++i) {
        char text[32];
        std::snprintf(text,sizeof text,"VRC3:%c:%06d:%s",'A'+i,second,boardChecksum(url).c_str());
        draw(text,QRCode::ErrorCorrectionLevel::Quality,i==1||i==2?w-232:32,i>=2?h-232:32,false);
    }
    draw(url,QRCode::ErrorCorrectionLevel::Medium,w/2,h/2,true);
    return pixels;
}

void layoutPositions() {
    const std::string page="https://www.netflix.com/watch/81756595";
    std::vector<uint8_t> frames[3]={legacyFrame(page,94),{},{}};
    directFrame(frames[1],page,94);
    DirectMovie(page,true,MovieLayout::centerClock).render(frames[2],94);
    for(int layout=0;layout<3;++layout) {
        const int w=layout==2?frameW/4:layout?frameW:legacyW;
        const int h=layout==2?frameH/4:layout?frameH:legacyH;
        const double scale=double(W)/w,top=(H-h*scale)/2;
        auto tags=decode(frames[layout].data(),w,h,w);
        require(tags.size()==4,"layout not decoded");
        for(const auto& tag:tags) {
            require(tag.layout==layout && tag.second==94 && tag.url==page,"wrong layout or payload");
            for(int k=0;k<4;++k) {
                const auto expected=feature(tag.corner,k,layout);
                const auto actual=local(tag.pixels[k].x*scale,top+tag.pixels[k].y*scale);
                require(std::hypot(expected.x-actual.x,expected.y-actual.y)*W<6,"marker geometry differs from the movie");
            }
        }
    }
}

// Typical player UI: a dimmed picture, title, control bar and center button.
struct PlayerUi { const char* name; double dim; int level; double bar,title,icon; };
std::vector<uint8_t> cover(std::vector<uint8_t> frame,const PlayerUi& ui) {
    constexpr int w=frameW,h=frameH;
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        double v=std::lerp(double(frame[y*w+x]),double(ui.level),ui.dim);
        if((y+.5)/h>1-ui.bar) v=x/12%5==0?220:30;
        if((y+.5)/h<ui.title) v=x<500 && x/7%2?230:30;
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

// Covered v7 centers must not turn a moving clock into a pause.
void centerClock() {
    const std::string page="https://www.netflix.com/watch/81756595";
    DirectMovie movie(page,false,MovieLayout::centerClock);
    std::vector<uint8_t> first,next;
    movie.render(first,94);
    movie.render(next,95);
    constexpr int w=frameW,h=frameH;
    for(int row=0;row<h;++row) {
        for(int x:{0,w-240})
            require(std::equal(first.data()+row*w+x,first.data()+row*w+x+240,next.data()+row*w+x),
                    "Static marker changed");
        std::fill_n(next.data()+row*w+240,w-480,255);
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
}

// Every permitted URL length must leave the center readable next to the markers.
void urlLengths() {
    for(size_t length:{20,26,27,42,43,62,63,84,85,106,107,110}) {
        std::string page="https://example.org/";
        page.resize(length,'a');
        std::vector<uint8_t> frame;
        directFrame(frame,page,86399);
        auto tags=decode(frame.data(),frameW,frameH,frameW);
        require(tags.size()==4 && tags.front().url==page && tags.front().second==86399,
                "URL length breaks the QR layout");
        const DirectMovie reference(page,false,MovieLayout::centerClock);
        const DirectMovie compact(page,true,MovieLayout::centerClock);
        std::vector<uint8_t> grid;
        for(int second:{0,9,10,99,100,999,1000,9999,10000,32109,76543,12345,86399}) {
            reference.render(frame,second);
            compact.render(grid,second);
            require(grid.size()==size_t(frameW/4)*(frameH/4),"Unexpected compact dimensions");
            for(int y=0;y<frameH;y+=4) for(int x=0;x<frameW;x+=4)
                require(grid[(y/4)*(frameW/4)+x/4]==frame[y*frameW+x],
                        "Clock digit changes differ from a fresh QR");
        }
        tags=decode(frame.data(),frameW,frameH,frameW);
        require(tags.size()==4 && tags.front().url==page && tags.front().second==86399,
                "URL length breaks the center clock");
    }
}

void playbackClock() {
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
    c.read(45,15900);
    require(std::abs(c.target(16000).seconds-45.15)<.001,"scrub phase was not reacquired");
    c.read(2,19900);
    require(c.target(20550).seconds<0,"seek on a delayed whole second after signal loss");
    c.read(3,20100);
    require(std::abs(c.target(20560).seconds-3.56)<.001,"lost phase after desktop reacquisition");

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

    // Start each scrub at a different fraction. A late desktop frame can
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
    constexpr int w=frameW/4,h=frameH/4;
    std::vector<uint8_t> grid;
    DirectMovie(page,true,MovieLayout::centerClock).render(grid,48);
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
        }
        auto fit=solve(eyes,obs);
        require(fit && fit->second==48 && norm(fit->pose.plane.o-pose.plane.o)<.1,
                "Filtered 2 px board pose");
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
                            {"controls",.5,0,.14,.09,0},{"button",.5,0,0,0,.20},{"everything",.75,0,.14,.09,.15}}) {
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

int main(int argc,char** argv) try {
    if((argc==6 || argc==7 || argc==9) && std::string(argv[1])=="--url-frames") {
        int start=std::stoi(argv[3]),step=std::stoi(argv[4]),n=std::stoi(argv[5]);
        int repeats=argc>=7 ? std::stoi(argv[6]) : 1;
        // Older movies are 888x496 (v5) or 960x540.
        int w=argc==9 ? std::stoi(argv[7]) : frameW,h=argc==9 ? std::stoi(argv[8]) : frameH;
        require(n>0 && n<=1000000 && start>=0 && step>0 && repeats>=1 && repeats<=60 &&
                w>0 && w<=W && h>0 && h<=H,"Bad frame arguments");
        std::string url=argv[2];
#ifdef _WIN32
        _setmode(_fileno(stdin),_O_BINARY);
#endif
        std::vector<uint8_t> bytes(w*h);
        for(int i=0;i<n;++i) for(int frame=0;frame<repeats;++frame) {
            require(fread(bytes.data(),1,bytes.size(),stdin)==bytes.size(),"Short QR movie");
            auto qr=decode(bytes.data(),w,h,w);
            if(qr.size()!=4) std::cerr<<"second="<<start+i*step<<" markers="<<qr.size()<<std::endl;
            require(qr.size()==4,"Not all four markers decoded");
            for(auto& tag:qr) {
                require(tag.url==url && tag.second==start+i*step,"Wrong URL or timestamp");
                const auto center=layouts[tag.layout].center(tag.corner);
                const auto a=tag.pixels[0],b=tag.pixels[2];
                require(std::abs((a.x+b.x)*W/(2*w)-center.x)<5 && std::abs((a.y+b.y)*H/(2*h)-center.y)<5,"Wrong QR quadrant");
            }
            if(repeats>1 && frame==0 && i%600==0) std::cout<<"verified through t="<<i<<std::endl;
        }
        require(std::getchar()==EOF,"Unexpected extra frames");
        std::cout<<n*repeats*5<<" QR verified, t="<<start<<".."<<(start+step*(n-1))<<std::endl;
        return 0;
    }
    if(argc!=1) return 2;
    centerAndClocks();
    centerClock();
    layoutPositions();
    smallMovieTracking();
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
            require(obs[e].size()>=3,"too few decoded QR codes");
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
        auto desktop=cams[0];
        desktop.left=-0.98;desktop.right=0.93;desktop.top=-0.65;desktop.bottom=0.72;
        desktop.width=1280;desktop.height=860;
        auto raw=render(desktop,target,boardPixels);
        auto tags=decode(raw.data(),desktop.width,desktop.height,desktop.width);
        auto mapping=calibrate(cams,*result,tags,desktop.width,desktop.height);
        require(mapping && mapping->rms<2.5,"cropped desktop calibration");
        auto moved=target;
        moved.plane.o={-0.20,0.12,-2.50};
        raw=render(desktop,moved,boardPixels);
        auto after=decode(raw.data(),desktop.width,desktop.height,desktop.width);
        auto track=solve({mapping->camera,Camera{}},{after,Tags{}},result->pose.width);
        require(track.has_value(),"desktop tracking");
        for(int eye=0;eye<2;++eye) for(int i=0;i<4;++i) {
            auto a=cams[eye].project(moved.point(feature(i,i)));
            auto b=cams[eye].project(track->pose.point(feature(i,i)));
            require(std::hypot(a.x-b.x,a.y-b.y)<5,"tracked corner projection");
        }
        tags.front().url="https://example.org/watch/42";
        require(!calibrate(cams,*result,tags,desktop.width,desktop.height),"mixed desktop URLs");
        tags.front().url=page;
        tags.front().pixels[2].x+=45;
        require(!calibrate(cams,*result,tags,desktop.width,desktop.height),"unrelated desktop view");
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
        std::cout<<"small desktop tags="<<marks.size()<<std::endl;
        require(marks.size()>=3,"QR too small for compact desktop view");
    }
    std::cout<<"Anchor tests passed\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
