#include "anchor.h"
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
void refineGrid(Tag& tag,const uint8_t* lum,int w,int h,int stride);
// Static markers identify a corner and the page, never a time.
std::optional<Tag> parseMarker(const std::string& s) {
    if(s.size()!=13 || !s.starts_with(qrPrefix) || s[3]<'A' || s[3]>'D' || s[4]!=':' ||
       s.find_first_not_of("0123456789ABCDEF",5)!=s.npos) return {};
    return Tag{s[3]-'A',-1,{},{},s.substr(5)};
}
} // namespace

Tags decode(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl,int* centerOnly) {
    using namespace ZXing;
    if(centerOnly) *centerOnly=-1;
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
    Tags tags;
    std::vector<std::pair<std::string,int>> centers;
    unsigned seen=0;
    for(const auto& item:ReadBarcodes({lum,width,height,ImageFormat::Lum,stride},options)) {
        if(!item.isValid()) continue;
        auto s=item.text();
        if(s.starts_with(qrPrefix) && s.size()>9 && s[8]==':' &&
           s.find_first_not_of("0123456789",3)==8 && validDirect(s.substr(9))) {
            const int second=std::stoi(s.substr(3,5));
            if(second>=86400) return {};
            centers.emplace_back(s.substr(9),second);
            continue;
        }
        auto tag=parseMarker(s);
        if(!tag) continue;
        if(seen&(1u<<tag->corner)) return {};
        if(!tags.empty() && tags.front().checksum!=tag->checksum) return {};
        seen|=1u<<tag->corner;
        for(int k=0;k<4;++k) {
            auto p=item.position()[k];
            tag->pixels[k]={double(p.x),double(p.y)};
        }
        tags.push_back(*tag);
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
        if(!binary) refineGrid(tag,lum,width,height,stride);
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

// A one-pixel disparity error can mean metres of depth on a distant
// screen. Refine the integer QR corners using the black-white transitions
// across the entire 25x25 symbol. Only decoded corner tags qualify.
void refineGrid(Tag& tag,const uint8_t* lum,int w,int h,int stride) {
    constexpr int size=25;
    constexpr double pitch=2./size;
    constexpr V2 corners[]={{-1,-1},{1,-1},{1,1},{-1,1}};
    // Map normalized module coordinates [-1,1] to the original image.
    Fit<8> mapping;
    for(int k=0;k<4;++k) {
        auto [u,v]=corners[k];
        auto [x,y]=tag.pixels[k];
        auto b=tag.pixels[(k+1)%4];
        if(std::hypot(x-b.x,y-b.y)<34) return;
        mapping.add({1,u,v,0,0,0,u*x,v*x},x);
        mapping.add({0,0,0,1,u,v,u*y,v*y},y);
    }
    Fit<8>::Row p;
    if(!mapping.solve(p) || std::abs(p[6])+std::abs(p[7])>.5) return;
    auto project=[&](double u,double v) {
        double q=1-p[6]*u-p[7]*v;
        return V2{(p[0]+u*p[1]+v*p[2])/q,(p[3]+u*p[4]+v*p[5])/q};
    };
    auto sample=[&](double u,double v) {
        auto pt=project(u,v);
        double x=pt.x-.5,y=pt.y-.5;
        if(!(x>=0 && y>=0 && x<w-1 && y<h-1)) return -1.;
        const auto* a=lum+size_t(y)*stride+int(x);
        double dx=x-int(x),dy=y-int(y);
        return (1-dy)*(a[0]*(1-dx)+a[1]*dx)+dy*(a[stride]*(1-dx)+a[stride+1]*dx);
    };
    double levels[size][size],lo=255,hi=0;
    for(int y=0;y<size;++y) for(int x=0;x<size;++x) {
        double c=sample((x+.5)*pitch-1,(y+.5)*pitch-1);
        if(c<0) return;
        levels[y][x]=c;
        lo=std::min(lo,c);
        hi=std::max(hi,c);
    }
    if(hi-lo<32) return;
    const double mid=(lo+hi)/2,margin=(hi-lo)*.22;
    // In module units the linearized homography has two affine rows
    // plus two shared perspective coefficients. Each contrast edge
    // constrains only the coordinate perpendicular to that edge.
    Fit<8> adjust;
    int counts[2]{};
    for(int y=0;y<size;++y) for(int x=0;x<size;++x) for(int axis:{0,1}) {
        if((axis?y:x)==0) continue;
        double a=levels[y-axis][x-1+axis],b=levels[y][x];
        if(std::min(a,b)>mid-margin || std::max(a,b)<mid+margin) continue;
        double u=(x+axis*.5)*pitch-1,v=(y+(1-axis)*.5)*pitch-1;
        // Locate the transition inside this pair of adjacent modules.
        double l=-.5,r=.5;
        for(int j=0;j<3;++j) {
            double t=.5*(l+r);
            auto c=sample(u+(1-axis)*pitch*t,v+axis*pitch*t);
            if((c<mid)==(a<mid)) {l=t;a=c;}
            else {r=t;b=c;}
        }
        if(std::abs(a-b)<1.) continue;
        const auto delta=l+(mid-a)*(r-l)/(b-a);
        if(axis) adjust.add({0,0,0,1,u,v,u*v,v*v},delta);
        else adjust.add({1,u,v,0,0,0,u*u,u*v},delta);
        ++counts[axis];
    }
    Fit<8>::Row d;
    if(counts[0]<60 || counts[1]<60 || !adjust.solve(d)) return;
    auto better=tag.pixels;
    for(int k=0;k<4;++k) {
        auto [u,v]=corners[k];
        const auto warp=u*d[6]+v*d[7];
        const auto du=d[0]+u*d[1]+v*d[2]+u*warp;
        const auto dv=d[3]+u*d[4]+v*d[5]+v*warp;
        auto q=project(u+du*pitch,v+dv*pitch);
        if(!(std::hypot(q.x-better[k].x,q.y-better[k].y)<=2.)) return;
        better[k]=q;
    }
    tag.pixels=better;
}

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

Tags readCorners(const uint8_t* lum,int stride,const Camera& view,const Transform& head,
                 const Pose& world,const std::string& lockedUrl) {
    Tags result;
    if(lockedUrl.empty()) return result;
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
        auto codes=decode(lum+size_t(top)*stride+left,w,h,stride,lockedUrl);
        for(auto& tag:codes) if(tag.corner==id && tag.url==lockedUrl) {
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
