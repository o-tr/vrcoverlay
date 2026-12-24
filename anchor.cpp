#include "anchor.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <stdexcept>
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
// A v7 marker has no observation of time until the center is read.
std::optional<Tag> parseMarker(const std::string& s) {
    if(s.size()==13 && s.starts_with("V7:") && s[3]>='A' && s[3]<='D' && s[4]==':' &&
       s.find_first_not_of("0123456789ABCDEF",5)==s.npos)
        return Tag{s[3]-'A',-1,{},{},s.substr(5),2};
    if(s.size()==17 && s.find_first_not_of("0123456789")==s.npos) {
        const auto value=std::stoull(s);
        const auto clock=value>>32;
        const auto id=clock/86400;
        if(id/4!=markerMagic) return {};
        char checksum[9];
        std::snprintf(checksum,sizeof checksum,"%08X",static_cast<unsigned>(value&0xffffffffu));
        return Tag{int(id%4),int(clock%86400),{},{},checksum,1};
    }
    if(s.size()!=22 || !s.starts_with("VRC3:") || s[5]<'A' || s[5]>'D' || s[6]!=':' ||
       s[13]!=':' || s.find_first_not_of("0123456789",7)!=13 ||
       s.find_first_not_of("0123456789ABCDEF",14)!=s.npos) return {};
    const int second=std::stoi(s.substr(7,6));
    if(second>=86400) return {};
    return Tag{s[5]-'A',second,{},{},s.substr(14),0};
}
} // namespace

Tags decode(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl) {
    using namespace ZXing;
    const auto options=ReaderOptions().setFormats(BarcodeFormat::QRCode)
        .setTryHarder(true).setTryInvert(false).setTryDownscale(false).setMaxNumberOfSymbols(12);
    Tags tags;
    std::vector<std::pair<std::string,int>> centers;
    unsigned seen=0;
    for(const auto& item:ReadBarcodes({lum,width,height,ImageFormat::Lum,stride},options)) {
        if(!item.isValid()) continue;
        auto s=item.text();
        if(validDirect(s)) { centers.emplace_back(s,-1); continue; }
        if(s.starts_with("V7:") && s.size()>9 && s[8]==':' &&
           s.find_first_not_of("0123456789",3)==8 && validDirect(s.substr(9))) {
            const int second=std::stoi(s.substr(3,5));
            if(second>=86400) return {};
            centers.emplace_back(s.substr(9),second);
            continue;
        }
        auto tag=parseMarker(s);
        if(!tag) continue;
        if(seen&(1u<<tag->corner)) return {};
        if(!tags.empty() && (tags.front().checksum!=tag->checksum || tags.front().second!=tag->second ||
                             tags.front().layout!=tag->layout)) return {};
        seen|=1u<<tag->corner;
        for(int k=0;k<4;++k) {
            auto p=item.position()[k];
            tag->pixels[k]={double(p.x),double(p.y)};
        }
        tags.push_back(*tag);
    }
    if(tags.empty()) return {};
    // A matching center or the current lock is required. Never infer a
    // timestamp from a static marker, even when the page is already known.
    std::string page;
    int second=tags.front().second;
    for(const auto& [url,time]:centers) if(boardChecksum(url)==tags.front().checksum) {
        if(!page.empty() || (time>=0)!=(tags.front().layout==2)) return {};
        page=url;
        if(time>=0) second=time;
    }
    if(page.empty() && !centers.empty()) return {};
    if(page.empty() && !lockedUrl.empty() && boardChecksum(lockedUrl)==tags.front().checksum)
        page=lockedUrl;
    for(auto& tag:tags) {tag.url=page;tag.second=second;}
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
                  std::optional<Region> region) {
    const auto r=region.value_or(Region{0,0,width,height});
    const auto* origin=lum+size_t(r.y)*stride+r.x;
    auto tags=decode(origin,r.width,r.height,stride,lockedUrl);
    if(tags.size()<4 || tags.front().url.empty() || tags.front().second<0) {
        const auto boosted=boostContrast(origin,r.width,r.height,stride);
        const auto more=decode(boosted.data(),r.width,r.height,r.width,lockedUrl);
        if(tags.empty()) tags=more;
        else if(!more.empty() && more.front().checksum==tags.front().checksum &&
                (more.front().second==tags.front().second || tags.front().second<0) &&
                more.front().layout==tags.front().layout) {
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
        auto all=decodeDimmed(lum,width,height,stride,lockedUrl);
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

// Recover a bearing and orientation from one calibrated eye. Depth is
// arbitrary until observations from the second eye set the metric scale.
std::optional<Pose> initialize(const Camera& cam,const Tags& tags) {
    Fit<8> fit;
    for(const auto& tag:tags) for(int k=0;k<4;++k) {
        auto [u,v]=feature(tag.corner,k,tag.layout);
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
std::optional<Estimate> refine(Pose p,const Stereo& cameras,const Observations& obs,
                               bool stereo,double fallback,int count) {
    const int n=int(obs[0].size()+obs[1].size())*4;
    double sq=0,worst=0;
    for(int iter=0;iter<=10;++iter) {
        Fit<7> fit;
        sq=worst=0;
        for(int e=0;e<2;++e) {
            auto& cam=cameras[e];
            for(const auto& tag:obs[e]) for(int k=0;k<4;++k) {
                V3 q=p.point(feature(tag.corner,k,tag.layout));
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
                    auto rot=cross(offset,grad);
                    fit.add({grad.x,grad.y,grad.z,rot.x,rot.y,rot.z,dot(offset,grad)},
                            value,std::min(1.0,2.0/std::sqrt(err+1e-10)));
                };
                add((cam.eye.x+cam.eye.z*(localEye.x/depth))*(cam.width/(cam.right-cam.left)/depth),dx);
                add((cam.eye.y+cam.eye.z*(localEye.y/depth))*(-cam.height/(cam.bottom-cam.top)/depth),dy);
            }
        }
        if(iter==10) break;
        if(!stereo) fit.add({0,0,0,0,0,0,1},std::log(fallback/p.width),1e9);
        Fit<7>::Row d;
        if(!fit.solve(d) || std::abs(d[6])>1.0) return {};
        p=update(p,d);
    }
    if(!(p.width>0.04 && p.width<300 && dot(p.plane.z,p.plane.o)<-0.025 &&
          sq/n<9.0 && worst<100.0)) return {};
    int second=obs[0].empty() ? obs[1][0].second : obs[0][0].second;
    return Estimate{p,std::sqrt(sq/n),count,second,stereo,{}};
}
} // namespace

std::optional<Estimate> solve(const Stereo& cams,const Observations& obs,double fallbackWidth) {
    int mask[2]{};
    std::string url,checksum;
    int second=-1,layout=0;
    for(int e=0;e<2;++e) for(auto& tag:obs[e]) {
        if(!checksum.empty() && (checksum!=tag.checksum || layout!=tag.layout)) return {};
        if(second>=0 && tag.second>=0 && second!=tag.second) return {};
        if(tag.second>=0) second=tag.second;
        checksum=tag.checksum;
        layout=tag.layout;
        if(!tag.url.empty()) {
            if(!url.empty() && url!=tag.url) return {};
            url=tag.url;
        }
        if(tag.corner<0 || tag.corner>=4 || (mask[e]&(1<<tag.corner))) return {};
        mask[e]|=1<<tag.corner;
    }
    int count=std::popcount(unsigned(mask[0]|mask[1]));
    if(count<2 || url.empty() || boardChecksum(url)!=checksum) return {};
    const bool stereo=(mask[0]&mask[1]) && norm(cams[0].eye.o-cams[1].eye.o)>0.001;
    if(!stereo && fallbackWidth<=0) return {};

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
                double relDepth=-cams[first].eye.unrotate(p.point(feature(tag.corner,k,tag.layout))-o).z;
                if(t>0 && relDepth>0) depths.push_back(t/relDepth);
            }
        }
        if(depths.size()<3) return {};
        std::sort(depths.begin(),depths.end());
        scale=depths[depths.size()/2];
    }
    p.plane.o=o+(p.plane.o-o)*scale;
    p.width*=scale;
    auto fit=refine(p,cams,obs,stereo,fallbackWidth,count);
    if(fit) {fit->url=url;fit->second=second;}
    return fit;
}

std::optional<Calibration> calibrate(const Stereo& eyes,const Estimate& fit,
                                     const Tags& desktop,int width,int height) {
    if(desktop.size()<2 || width<=0 || height<=0) return {};
    unsigned seen=0;
    for(const auto& t:desktop) {
        if(t.url!=fit.url || t.layout!=desktop.front().layout || t.corner<0 || t.corner>=4 || (seen&(1u<<t.corner)) ||
           std::abs(t.second-fit.second)>1) return {};
        seen|=1u<<t.corner;
    }
    std::optional<Calibration> best;
    // For each candidate eye fit pixel = offset + focalLength * raySlope.
    // An independent app camera is only usable if it agrees with this model.
    for(auto eye:{eyes[0].eye,eyes[1].eye,Transform{}}) {
        Fit<2> x,y;
        for(auto& tag:desktop) for(int k=0;k<4;++k) {
            auto q=eye.unrotate(fit.pose.point(feature(tag.corner,k,tag.layout))-eye.o);
            if(q.z>=-0.01) return {};
            x.add({1,-q.x/q.z},tag.pixels[k].x);
            y.add({1, q.y/q.z},tag.pixels[k].y);
        }
        Fit<2>::Row u,v;
        if(!x.solve(u)||!y.solve(v)) continue;
        if(!(u[1]>width*0.08 && v[1]>height*0.08 && u[1]<width*8 && v[1]<height*8)) continue;
        Camera cam{eye,-u[0]/u[1],(width-u[0])/u[1],-v[0]/v[1],(height-v[0])/v[1],width,height};
        double err=0,worst=0;
        for(auto& tag:desktop) for(int k=0;k<4;++k) {
            auto pred=cam.project(fit.pose.point(feature(tag.corner,k,tag.layout)));
            auto dx=pred.x-tag.pixels[k].x,dy=pred.y-tag.pixels[k].y;
            err+=dx*dx+dy*dy;
            worst=std::max(worst,dx*dx+dy*dy);
        }
        double rms=std::sqrt(err/(4*desktop.size()));
        if(rms<2.8 && worst<64 &&
           (!best || rms<best->rms)) best=Calibration{cam,rms};
    }
    return best;
}

std::optional<Region> boardRegion(const Camera& desktop,const Transform& head,const Pose& world) {
    double x0=desktop.width,y0=desktop.height,x1=0,y1=0;
    // The margin covers head and board movement between two captures.
    constexpr double u=.5*1.3,v=.28125*1.3;
    for(V2 corner:{V2{-u,v},V2{u,v},V2{u,-v},V2{-u,-v}}) {
        const auto p=head.unrotate(world.point(corner)-head.o);
        if(desktop.eye.unrotate(p-desktop.eye.o).z>-.05) return {};
        const auto pixel=desktop.project(p);
        x0=std::min(x0,pixel.x);x1=std::max(x1,pixel.x);
        y0=std::min(y0,pixel.y);y1=std::max(y1,pixel.y);
    }
    const int left=int(std::clamp(x0,0.,double(desktop.width))),top=int(std::clamp(y0,0.,double(desktop.height)));
    const int right=int(std::clamp(x1,0.,double(desktop.width))),bottom=int(std::clamp(y1,0.,double(desktop.height)));
    if(right-left<64 || bottom-top<64) return {};
    return Region{left,top,right-left,bottom-top};
}
} // namespace anchor
