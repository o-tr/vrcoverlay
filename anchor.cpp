#include "anchor.h"
#include "fiducial.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <stdexcept>
#include <span>
#include <ReadBarcode.h>

namespace anchor {

vr::HmdMatrix34_t Transform::matrix() const {
    return {{{float(x.x),float(y.x),float(z.x),float(o.x)},
             {float(x.y),float(y.y),float(z.y),float(o.y)},
             {float(x.z),float(y.z),float(z.z),float(o.z)}}};
}
Transform Transform::from(const vr::HmdMatrix34_t& a) {
    auto col=[&](int i)->V3{return {a.m[0][i],a.m[1][i],a.m[2][i]};};
    return {col(3),col(0),col(1),col(2)};
}

V2 Camera::slope(V2 p) const {
    return {left+(right-left)*p.x/width,-top-(bottom-top)*p.y/height};
}
V2 Camera::project(V3 p) const {
    auto q=eye.unrotate(p-eye.o);
    return {width*(-q.x/q.z-left)/(right-left),height*(q.y/q.z-top)/(bottom-top)};
}

namespace {
// Normal equations for small dense least-squares problems.
template<int N> struct Fit {
    using Row=std::array<double,N>;
    double a[N][N+1]{};
    void add(const Row& r,double b,double weight=1) {
        for(int i=0;i<N;++i) {
            for(int j=0;j<N;++j) a[i][j]+=weight*r[i]*r[j];
            a[i][N]+=weight*b*r[i];
        }
    }
    bool solve(Row& result) {
        for(int j=0;j<N;++j) {
            int pivot=j;
            for(int i=j+1;i<N;++i)
                if(std::abs(a[i][j])>std::abs(a[pivot][j])) pivot=i;
            if(std::abs(a[pivot][j])<1e-12) return false;
            if(pivot!=j) std::swap(a[j],a[pivot]);
            const double scale=1/a[j][j];
            for(int k=j;k<=N;++k) a[j][k]*=scale;
            for(int i=0;i<N;++i) if(i!=j) {
                const double f=a[i][j];
                for(int k=j;k<=N;++k) a[i][k]-=f*a[j][k];
            }
        }
        for(int j=0;j<N;++j) result[j]=a[j][N];
        return true;
    }
};

// Measure the QR in board space. The corner frames give a homography even
// when the center is too oblique for the QR finder patterns. Sample one
// luminance at the middle of each 2x2 module and keep a clean quiet zone.
std::optional<std::string> readCenter(const uint8_t* lum,int width,int height,int stride,const Tags& tags) {
    if(tags.size()<2) return {};
    Fit<8> fit;
    for(const auto& tag:tags) for(int k=0;k<4;++k) {
        auto [u,v]=feature(tag.corner,k);
        auto [x,y]=tag.pixels[k];
        fit.add({1,u,v,0,0,0,u*x,v*x},x);
        fit.add({0,0,0,1,u,v,u*y,v*y},y);
    }
    Fit<8>::Row a;
    if(!fit.solve(a)) return {};
    constexpr int maxSide=maxClockModules,margin=5,side=maxSide+2*margin;
    std::array<uint8_t,side*side> image{};
    int lo=255,hi=0;
    for(int y=0;y<maxSide;++y) for(int x=0;x<maxSide;++x) {
        const double u=(x-maxSide/2)*2.-1,v=frameH/2-clockCenter+1-(y-maxSide/2)*2.;
        double d=frameW-a[6]*u-a[7]*v;
        double px=(frameW*a[0]+u*a[1]+v*a[2])/d-.5,py=(frameW*a[3]+u*a[4]+v*a[5])/d-.5;
        if(!(px>=0 && py>=0 && px<width-1 && py<height-1)) continue;
        const auto* p=lum+size_t(py)*stride+int(px);
        double dx=px-int(px),dy=py-int(py);
        int c=int((1-dy)*(p[0]*(1-dx)+p[1]*dx)+dy*(p[stride]*(1-dx)+p[stride+1]*dx)+.5);
        lo=std::min(lo,c);
        hi=std::max(hi,c);
        image[(margin+y)*side+margin+x]=uint8_t(c);
    }
    if(hi-lo<20) return {};
    for(auto& value:image) value=value>(hi+lo)/2 ? 0 : 255;
    using namespace ZXing;
    const auto options=ReaderOptions().setFormats(BarcodeFormat::QRCode)
        .setIsPure(true).setTryInvert(false).setBinarizer(Binarizer::FixedThreshold);
    auto code=ReadBarcode({image.data(),side,side,ImageFormat::Lum},options);
    if(code.isValid()) return code.text();
    return {};
}

std::vector<std::string> scanCenters(const uint8_t* lum,int width,int height,int stride,const Tags& tags) {
    if(auto center=readCenter(lum,width,height,stride,tags)) return {*center};
    // With fewer anchors, a visible center can still supply the clock.
    using namespace ZXing;
    // Only the center is a QR. Normalize its polarity once, rather than
    // asking the QR detector to search the entire image twice.
    std::vector<uint8_t> inverted(size_t(width)*height);
    for(int y=0;y<height;++y) {
        const auto* src=lum+size_t(y)*stride;
        auto* row=inverted.data()+size_t(y)*width;
        for(int x=0;x<width;++x) row[x]=255-src[x];
    }
    lum=inverted.data();
    stride=width;
    auto options=ReaderOptions().setFormats(BarcodeFormat::QRCode)
        .setTryHarder(true).setTryInvert(false).setTryDownscale(false).setMaxNumberOfSymbols(12);
    // A native binary frame can align every module with ZXing's 8x8
    // threshold cells. Then no cell has contrast and a video black that
    // decodes to e.g. 5 (instead of 0) vanishes. Ordinary scenes exit early.
    bool binary=true;
    if(width>0 && height>0) {
        uint8_t levels[2]={0,255};
        bool seen[2]{};
        for(int y=0;y<height && binary;++y) for(int x=0;x<width;++x) {
            const auto value=lum[size_t(y)*stride+x];
            const int i=value>=128;
            if(seen[i] && levels[i]!=value) {binary=false;break;}
            levels[i]=value;
            seen[i]=true;
        }
        if(binary && seen[0] && seen[1] && levels[1]-levels[0]>32)
            options.setBinarizer(Binarizer::FixedThreshold);
    }
    std::vector<std::string> out;
    for(const auto& item:ReadBarcodes({lum,width,height,ImageFormat::Lum,stride},options))
        if(item.isValid()) out.push_back(item.text());
    return out;
}
} // namespace

Tags decode(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl,int* centerOnly) {

    if(centerOnly) *centerOnly=-1;
    auto tags=fiducial::find(lum,width,height,stride);
    if(tags.empty() && (!centerOnly || lockedUrl.empty())) return {};
    std::vector<std::pair<std::string,int>> centers;
    for(const auto& s:scanCenters(lum,width,height,stride,tags)) {
        if(s.starts_with(qrPrefix) && s.size()>9 && s[8]==':' &&
           s.find_first_not_of("0123456789",3)==8 && validDirect(s.substr(9))) {
            const int second=std::stoi(s.substr(3,5));
            if(second>=86400) return {};
            centers.emplace_back(s.substr(9),second);
        }
    }
    if(tags.empty()) {
        if(centerOnly && !lockedUrl.empty() && centers.size()==1 && centers.front().first==lockedUrl)
            *centerOnly=centers.front().second;
        return {};
    }
    // A matching center or the current lock is required. Never infer a
    // timestamp from a static marker, even when the page is already known.
    std::string page;
    int second=-1;
    for(const auto& [url,time]:centers) if(boardChecksum(url)==tags.front().checksum) {
        if(!page.empty()) return {};
        page=url;
        second=time;
    }
    if(page.empty() && !centers.empty()) return {};
    if(page.empty() && !lockedUrl.empty() && boardChecksum(lockedUrl)==tags.front().checksum)
        page=lockedUrl;
    for(auto& tag:tags) {
        tag.url=page;tag.second=second;
    }
    return tags;
}

std::vector<uint8_t> boostContrast(const uint8_t* lum,int width,int height,int stride) {
    // Subtract the darkest level nearby and amplify the rest. Brighter
    // surroundings only saturate, so they cannot hide a dark board. The
    // neighbourhood is wide enough to reach a black module from any white area.
    // This runs on most scans, so the inner loops are kept simple enough for
    // the compiler to vectorize.
    constexpr int cell=8,gain=6;
    const int cols=(width+cell-1)/cell,rows=(height+cell-1)/cell,full=width/cell;
    const int radius=std::max(4,std::max(width,height)/(12*cell));
    std::vector<uint8_t> low(size_t(cols)*rows,255);
    for(int y=0;y<height;++y) {
        const auto* src=lum+size_t(y)*stride;
        auto* row=low.data()+size_t(y/cell)*cols;
        for(int c=0;c<full;++c) {
            auto v=row[c];
            for(int i=0;i<cell;++i) v=std::min(v,src[c*cell+i]);
            row[c]=v;
        }
        for(int x=full*cell;x<width;++x) row[full]=std::min(row[full],src[x]);
    }
    // Minimum of each row, then of each column, one whole offset at a time.
    auto merge=[](uint8_t* to,const uint8_t* from,int count) {
        for(int i=0;i<count;++i) to[i]=std::min(to[i],from[i]);
    };
    auto line=low;
    for(int y=0;y<rows;++y) {
        const auto* from=low.data()+size_t(y)*cols;
        auto* to=line.data()+size_t(y)*cols;
        for(int d=1;d<=std::min(radius,cols-1);++d) {
            merge(to,from+d,cols-d);
            merge(to+d,from,cols-d);
        }
    }
    low=line;
    for(int y=0;y<rows;++y)
        for(int i=std::max(0,y-radius);i<=std::min(rows-1,y+radius);++i)
            merge(low.data()+size_t(y)*cols,line.data()+size_t(i)*cols,cols);
    std::vector<uint8_t> out(size_t(width)*height);
    auto stretch=[](uint8_t value,uint8_t base) {return uint8_t(std::min(255,(value-base)*gain));};
    for(int y=0;y<height;++y) {
        const auto* src=lum+size_t(y)*stride;
        const auto* row=low.data()+size_t(y/cell)*cols;
        auto* dst=out.data()+size_t(y)*width;
        for(int c=0;c<full;++c)
            for(int i=0;i<cell;++i) dst[c*cell+i]=stretch(src[c*cell+i],row[c]);
        for(int x=full*cell;x<width;++x) dst[x]=stretch(src[x],row[full]);
    }
    return out;
}

Tags decodeDimmed(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl,
                  std::optional<Region> region,int* centerOnly) {
    const auto r=region.value_or(Region{0,0,width,height});
    const auto* origin=lum+size_t(r.y)*stride+r.x;
    auto tags=decode(origin,r.width,r.height,stride,lockedUrl,centerOnly);
    if(tags.size()<4 || tags.front().url.empty() || tags.front().second<0) {
        const auto boosted=boostContrast(origin,r.width,r.height,stride);
        int clock=-1;
        const auto more=decode(boosted.data(),r.width,r.height,r.width,lockedUrl,&clock);
        if(centerOnly && clock>=0) *centerOnly=*centerOnly<0 || *centerOnly==clock ? clock : -1;
        if(tags.empty()) tags=more;
        else if(!more.empty() && more.front().checksum==tags.front().checksum &&
                (more.front().second==tags.front().second || tags.front().second<0)) {
            for(const auto& tag:more)
                if(std::none_of(tags.begin(),tags.end(),[&](const Tag& t){return t.corner==tag.corner;}))
                    tags.push_back(tag);
            const auto page=tags.front().url.empty() ? more.front().url : tags.front().url;
            for(auto& tag:tags) {tag.url=page;tag.second=more.front().second;}
        }
    }
    for(auto& tag:tags) for(auto& p:tag.pixels) {p.x+=r.x;p.y+=r.y;}
    // One marker cannot place a board, and it may be what is left where a
    // moved board used to be. Search the whole image as well.
    if((r.width!=width || r.height!=height) && tags.size()<2) {
        auto all=decodeDimmed(lum,width,height,stride,lockedUrl,{},centerOnly);
        if(all.size()>=tags.size()) return all;
    }
    return tags;
}

namespace {
// Recover a bearing and orientation from one calibrated eye. Depth is
// arbitrary until observations from the second eye set the metric scale.
std::optional<Pose> initialize(const Camera& cam,const Tags& tags) {
    Fit<8> fit;
    for(const auto& tag:tags) for(int k=0;k<4;++k) {
        auto [u,v]=feature(tag.corner,k);
        auto [x,y]=cam.slope(tag.pixels[k]);
        fit.add({1,0,u,0,u*x,v,0,v*x},x);
        fit.add({0,1,0,u,u*y,0,v,v*y},y);
    }
    Fit<8>::Row r;
    if(!fit.solve(r)) return {};
    V3 x{r[2],r[3],r[4]},y{r[5],r[6],r[7]};
    double w=norm(x),h=norm(y);
    if(!(w>0.01 && h>0.01 && w/h>0.60 && w/h<1.65 && std::abs(dot(x,y))<0.55*w*h))
        return {};
    auto z=unit(cross(x,y));
    x=unit(unit(x)+cross(unit(y),z));
    y=cross(z,x);
    Transform t{{r[0],r[1],-1},x,y,z};
    return Pose{cam.eye*t,(w+h)*0.5};
}

Pose update(Pose p,const Fit<7>::Row& d) {
    auto& m=p.plane;
    m.o=m.o+V3{d[0],d[1],d[2]};
    V3 omega{d[3],d[4],d[5]};
    m.x=unit(m.x+cross(omega,m.x));
    m.z=unit(cross(m.x,m.y+cross(omega,m.y)));
    m.y=cross(m.z,m.x);
    p.width*=std::exp(d[6]);
    return p;
}

// A rigid rectangular board has one scale, one translation and one rotation.
// Use all observed corners (including partial visibility) in a joint fit.
// Reject a mixed or inconsistent board rather than guessing at a large depth.
std::optional<Estimate> refine(Pose p,std::span<const CornerSample> samples,bool stereo,double fallback,int count) {
    const int n=int(samples.size())*4;
    double sq=0,worst=0;
    for(int iter=0;iter<=10;++iter) {
        Fit<7> fit;
        sq=worst=0;
        for(const auto& sample:samples) {
            const auto& cam=sample.camera;
            const auto& tag=sample.tag;
            for(int k=0;k<4;++k) {
                V3 q=p.point(feature(tag.corner,k));
                V3 offset=q-p.plane.o;
                V3 localEye=cam.eye.unrotate(q-cam.eye.o);
                const double depth=-localEye.z;
                if(!(depth>0.04 && depth<500)) return {};
                auto screen=cam.project(q);
                double dx=tag.pixels[k].x-screen.x,dy=tag.pixels[k].y-screen.y;
                double err=dx*dx+dy*dy;
                sq+=err;
                worst=std::max(worst,err);
                auto add=[&](V3 grad,double value) {
                    auto rot=count==1 ? V3{} : cross(offset,grad);
                    fit.add({grad.x,grad.y,grad.z,rot.x,rot.y,rot.z,dot(offset,grad)},
                            value,std::min(1.0,2.0/std::sqrt(err+1e-10)));
                };
                add((cam.eye.x+cam.eye.z*(localEye.x/depth))*(cam.width/(cam.right-cam.left)/depth),dx);
                add((cam.eye.y+cam.eye.z*(localEye.y/depth))*(-cam.height/(cam.bottom-cam.top)/depth),dy);
            }
        }
        if(iter==10) break;
        if(!stereo) fit.add({0,0,0,0,0,0,1},std::log(fallback/p.width),1e9);
        if(count==1) for(int j=3;j<=5;++j) fit.a[j][j]=1;
        Fit<7>::Row d;
        if(!fit.solve(d) || std::abs(d[6])>1.0) return {};
        p=update(p,d);
    }
    if(!(p.width>0.04 && p.width<300 && dot(p.plane.z,p.plane.o-samples.back().camera.eye.o)<-0.025 &&
          sq/n<9.0 && worst<100.0)) return {};
    return Estimate{p,std::sqrt(sq/n),count,-1,stereo,{}};
}
// Initialize scale from simultaneous eyes only. A single shared tag can
// provide scale even when the other visible tag came from a previous frame.
std::optional<Pose> seedPose(const Stereo& cams,const Observations& obs,double fallbackWidth,bool stereo) {
    int first=obs[1].size()>obs[0].size()?1:0;
    auto initial=initialize(cams[first],obs[first]);
    if(!initial) return {};
    Pose p=*initial;
    const auto o=cams[first].eye.o;
    double scale=fallbackWidth/p.width;
    if(stereo) {
        // Intersect corresponding viewing rays. Median keeps a single noisy
        // QR corner from dominating when disparity is only a few pixels.
        std::vector<double> depths;
        const auto& other=cams[1-first];
        for(auto& tag:obs[first]) for(auto& match:obs[1-first]) if(tag.corner==match.corner) {
            for(int k=0;k<4;++k) {
                auto l=cams[first].slope(tag.pixels[k]),r=other.slope(match.pixels[k]);
                auto a=cams[first].eye.rotate({l.x,l.y,-1});
                auto b=other.eye.rotate({r.x,r.y,-1});
                auto n=cross(a,b);
                if(dot(n,n)<1e-9) continue;
                double t=dot(cross(other.eye.o-o,b),n)/dot(n,n);
                double relDepth=-cams[first].eye.unrotate(p.point(feature(tag.corner,k))-o).z;
                if(t>0 && relDepth>0) depths.push_back(t/relDepth);
            }
        }
        if(depths.size()<3) return {};
        std::sort(depths.begin(),depths.end());
        scale=depths[depths.size()/2];
    }
    p.plane.o=o+(p.plane.o-o)*scale;
    p.width*=scale;
    return p;
}

int distinct(std::span<const CornerSample> samples) {
    unsigned mask=0;
    for(const auto& sample:samples) mask|=1u<<sample.tag.corner;
    return std::popcount(mask);
}
} // namespace

std::optional<Estimate> CornerHistory::observe(const Stereo& eyes,const Transform& head,const Observations& obs,
                                                uint64_t time,const Pose* prior,double fallbackWidth) {
    if((obs[0].empty() && obs[1].empty()) || (!samples.empty() && (time<last || (time==last && !prior)))) return {};
    const auto& first=obs[0].empty()?obs[1].front():obs[0].front();
    int mask[2]{},second=-1;
    std::string url;
    for(int i=0;i<2;++i) for(const auto& t:obs[i]) {
        if(t.corner<0 || t.corner>=4 || (mask[i]&(1<<t.corner)) ||
           t.checksum!=first.checksum || (second>=0 && t.second>=0 && second!=t.second)) return {};
        if(t.second>=0) second=t.second;
        if(!t.url.empty()) {
            if(!url.empty() && url!=t.url) return {};
            url=t.url;
        }
        mask[i]|=1<<t.corner;
    }
    if(!url.empty() && boardChecksum(url)!=first.checksum) return {};

    // Store only marker corners, never images. The checksum binds the URL
    // to the corners; a missing center can supply neither a new URL nor a time.
    constexpr uint64_t windowMs=350;
    if(!samples.empty() && (time-last>windowMs ||
       first.checksum!=samples.back().tag.checksum || (!page.empty() && !url.empty() && url!=page))) {
        samples.clear();
        page.clear();
        stereoSeed.reset();
        lastClock.reset();
    }
    if(!url.empty()) page=url;
    last=time;
    std::erase_if(samples,[&](const auto& sample){return time-sample.time>windowMs;});
    auto cams=eyes;
    const auto start=samples.size();
    for(int i=0;i<2;++i) {
        cams[i].eye=head*eyes[i].eye;
        for(const auto& tag:obs[i]) samples.push_back({cams[i],tag,time});
    }
    const bool stereo=(mask[0]&mask[1]) && norm(cams[0].eye.o-cams[1].eye.o)>0.001;
    if(!prior && stereo) {
        // Depth belongs to the original pair of eyes. Never triangulate
        // one left and one right observation from unrelated moments.
        stereoSeed=seedPose(cams,obs,0,true);
        seedTime=time;
    }
    if(page.empty()) return {};
    if(second>=0) lastClock=ClockSample{second,time};
    if(lastClock && time-lastClock->time>windowMs) lastClock.reset();
    auto fit=[&](std::span<const CornerSample> data)->std::optional<Estimate> {
        const int count=distinct(data);
        if(!prior && count<2) return {};
        // A known board is rigid. Re-estimating depth and scale together
        // from a few pixels of disparity makes a stationary screen breathe.
        const bool measureScale=!prior && stereoSeed && seedTime>=data.front().time;
        const double width=prior?prior->width:fallbackWidth;
        if(!measureScale && !(width>0)) return {};
        auto seed=prior ? std::optional<Pose>(*prior) :
            measureScale ? stereoSeed : seedPose(cams,obs,width,false);
        if(!seed) return {};
        auto result=refine(*seed,data,measureScale,width,count);
        if(!result && prior && stereo && count>=2) {
            if(auto fresh=seedPose(cams,obs,0,true))
                result=refine(*fresh,data,true,0,count);
        }
        if(result) {
            result->url=page;
            result->second=second; // never replay a time from the history
            result->stereo=stereo || measureScale;
        }
        return result;
    };
    // Once scale is known, a complete stereo frame gives the current
    // pose. Averaging it with older rays biases a moving board backwards.
    // Keep the history for acquisition and partial observations.
    if(prior && start && stereo && std::popcount(unsigned(mask[0]|mask[1]))>=2) {
        samples.erase(samples.begin(),samples.begin()+start);
        return fit(samples);
    }
    auto result=fit(samples);
    if(!result && start) {
        // A jump should not drag the fit through the old board for 350 ms.
        // Retry the fresh measurements alone before retiring the old track.
        result=fit(std::span<const CornerSample>(samples).subspan(start));
        if(result) samples.erase(samples.begin(),samples.begin()+start);
    }
    return result;
}

std::optional<Estimate> solve(const Stereo& cams,const Observations& obs,double fallbackWidth) {
    return CornerHistory{}.observe(cams,{},obs,0,nullptr,fallbackWidth);
}

void BoardVisibility::observe(uint64_t time,const std::string& page,const Observations& obs,
                              bool knownCenter) {
    if(time<=lastSeen || page.empty()) return;
    // The decoder supplies a center-only time exclusively for the locked
    // URL. Corners outside that board (including unbound codes) don't count.
    if(knownCenter) lastSeen=time;
    for(const auto& eye:obs) for(const auto& tag:eye)
        if(tag.url==page) {lastSeen=time;return;}
}

std::optional<Pose> BoardMotion::predict(const Pose& measured,double timeMs,double leadMs) {
    const auto old=previous;
    const double dt=timeMs-previousMs;
    const auto& a=old.plane;
    const auto& b=measured.plane;
    const auto move=b.o-a.o;
    const auto turn=(cross(a.x,b.x)+cross(a.y,b.y)+cross(a.z,b.z))*.5;
    const double distance=norm(move)/measured.width,angle=norm(turn);
    const bool continuous=dt>=3 && dt<=80 && leadMs>0 &&
        std::abs(old.width-measured.width)<=.001*measured.width;
    // Repeated scene images can arrive between distinct positions. Use
    // the last measured cadence, never assume a fixed repetition count.
    if(continuous && distance<.0006 && angle<.002) {
        if(moving && dt<.85*interval) return ahead(leadMs+dt);
        if(dt>1.5*interval) {moving=false;span=0;}
        return {};
    }
    previous=measured;
    previousMs=timeMs;
    interval=dt;
    if(!continuous || distance>.075 || angle>.10 || dot(a.x,b.x)<.99 || dot(a.z,b.z)<.99) {
        moving=false;
        span=0;
        return {};
    }
    // Require consistent direction and speed in two consecutive intervals.
    // Sum displacements over a short duration to reject timing jitter.
    moving=span>0 && dot(shift,move)>.8*norm(shift)*norm(move) &&
        norm(shift*(dt/span)-move)<.6*norm(move)+measured.width*.0005;
    if(!moving) {
        shift=move;
        spin=turn;
        span=dt;
        return {};
    }
    const double weight=std::min(1.,32/span);
    shift=shift*weight+move;
    spin=dot(spin,turn)>.8*norm(spin)*norm(turn) ? spin*weight+turn : turn;
    span=span*weight+dt;
    return ahead(leadMs);
}

Pose BoardMotion::ahead(double leadMs) const {
    const double fraction=std::min({leadMs/span,40/span,.035*previous.width/norm(shift)});
    const auto delta=shift*fraction;
    V3 rotation{};
    if(norm(spin)>0)
        rotation=spin*std::min(fraction,.04/norm(spin));
    return update(previous,{delta.x,delta.y,delta.z,rotation.x,rotation.y,rotation.z,0});
}

std::optional<BoardStability::Placement> BoardStability::select(const Pose& locked,const Pose& sample,
                                                              std::optional<Pose> prediction,double timeMs,
                                                              const Transform& head) {
    // Express both translation and rotation as fractions of screen width.
    // Measure against the displayed anchor, not the preceding sample, so a
    // slow intentional movement can still leave the stationary region.
    auto change=[&](const Pose& p) {
        return std::max({norm(p.plane.o-locked.plane.o)/locked.width,
                         .5*norm(p.plane.x-locked.plane.x),.5*norm(p.plane.z-locked.plane.z),
                         .5*std::abs(p.width/locked.width-1)});
    };
    const auto dt=timeMs-lastMs;
    lastMs=timeMs;
    const bool continuous=average.width>0 && dt>0 && dt<=150;
    if(!continuous) {average=locked;following=false;settleUntil=0;}
    const auto delta=change(sample);
    // A small timing difference between a submitted pair of eyes and its
    // head pose can imitate board motion. Widen the gate in proportion to
    // the movement of the viewing ray at the depth of this screen.
    const auto turn=std::max(norm(head.z-lastHead.z),norm(head.x-lastHead.x));
    const auto travel=norm(head.o-lastHead.o)+turn*norm(locked.plane.o-head.o);
    lastHead=head;
    const double extra=continuous?std::min(.0055,2*travel/locked.width):.0055;
    following=delta>=.0035+extra || (prediction && following);
    if(following) settleUntil=timeMs+60;
    if(following || timeMs<settleUntil) {
        // Pass the last few real measurements through after a reversal
        // or stop, even across duplicate frames. Never extend the forecast
        // during this grace period.
        average=sample;
        if(!following && delta<.0001) return {};
        return Placement{sample,following?prediction:std::nullopt};
    }
    // Smooth only small corrections. A time-based weight works across scan
    // rates. Rebuild an orthonormal frame before passing it to SteamVR.
    const double weight=1-std::exp(-(continuous?std::min(dt,45.):20.)/55.);
    auto blend=[&](V3 a,V3 b){return a+(b-a)*weight;};
    auto& a=average.plane;
    const auto& b=sample.plane;
    a.o=blend(a.o,b.o);
    a.x=unit(blend(a.x,b.x));
    a.z=unit(cross(a.x,blend(a.y,b.y)));
    a.y=cross(a.z,a.x);
    average.width=std::lerp(average.width,sample.width,weight);
    if(change(average)<.0025+.25*extra) return {};
    return Placement{average,{}};
}

Tags scanCorners(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl) {
    if(lockedUrl.empty()) return {};
    auto tags=fiducial::find(lum,width,height,stride);
    if(tags.empty()) {
        const auto boosted=boostContrast(lum,width,height,stride);
        tags=fiducial::find(boosted.data(),width,height,width);
    }
    if(tags.empty() || tags.front().checksum!=boardChecksum(lockedUrl)) return {};
    for(auto& tag:tags) tag.url=lockedUrl;
    return tags;
}

Tags readCorners(const uint8_t* lum,int stride,const Camera& view,const Transform& head,
                 const Pose& world,const std::string& lockedUrl) {
    Tags result;
    if(lockedUrl.empty()) return result;
    const auto checksum=boardChecksum(lockedUrl);
    auto cam=view;
    cam.eye=head*view.eye;
    for(int id=0;id<4;++id) {
        double x0=cam.width,y0=cam.height,x1=0,y1=0;
        bool behind=false;
        for(int k=0;k<4;++k) {
            const auto q=world.point(feature(id,k));
            if(cam.eye.unrotate(q-cam.eye.o).z>-.05) {behind=true;break;}
            const auto p=cam.project(q);
            x0=std::min(x0,p.x);x1=std::max(x1,p.x);
            y0=std::min(y0,p.y);y1=std::max(y1,p.y);
        }
        if(behind || x1<=x0 || y1<=y0) continue;
        const double extra=std::max(x1-x0,y1-y0)*.25+4;
        const int left=int(std::max(0.,x0-extra)),top=int(std::max(0.,y0-extra));
        const int w=int(std::min(double(cam.width),x1+extra))-left;
        const int h=int(std::min(double(cam.height),y1+extra))-top;
        if(w<40 || h<40) continue;
        auto codes=fiducial::find(lum+size_t(top)*stride+left,w,h,stride);
        for(auto& tag:codes) if(tag.corner==id && tag.checksum==checksum) {
            tag.url=lockedUrl;
            for(auto& point:tag.pixels) {point.x+=left;point.y+=top;}
            tag.second=-1;
            result.push_back(std::move(tag));
            break;
        }
    }
    return result;
}

std::optional<Region> boardRegion(const Camera& view,const Transform& head,const Pose& world) {
    double x0=view.width,y0=view.height,x1=0,y1=0;
    // The margin covers head and board movement between two captures.
    constexpr double u=.5*1.3,v=.28125*1.3;
    for(V2 corner:{V2{-u,v},V2{u,v},V2{u,-v},V2{-u,-v}}) {
        const auto p=head.unrotate(world.point(corner)-head.o);
        if(view.eye.unrotate(p-view.eye.o).z>-.05) return {};
        const auto pixel=view.project(p);
        x0=std::min(x0,pixel.x);x1=std::max(x1,pixel.x);
        y0=std::min(y0,pixel.y);y1=std::max(y1,pixel.y);
    }
    const int left=int(std::clamp(x0,0.,double(view.width))),top=int(std::clamp(y0,0.,double(view.height)));
    const int right=int(std::clamp(x1,0.,double(view.width))),bottom=int(std::clamp(y1,0.,double(view.height)));
    if(right-left<64 || bottom-top<64) return {};
    return Region{left,top,right-left,bottom-top};
}
} // namespace anchor
