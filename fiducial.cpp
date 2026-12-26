#include "fiducial.h"
#include <algorithm>

namespace anchor::fiducial {
namespace {
using Quad=std::array<V2,4>;

std::optional<unsigned> correct(unsigned word) {
    unsigned syndrome=0;
    for(unsigned i=1;i<=15;++i) if(word&(1u<<(i-1))) syndrome^=i;
    if(syndrome) {
        if(!(std::popcount(word)&1)) return {}; // double error
        word^=1u<<(syndrome-1);
    }
    unsigned value=0;
    for(unsigned i=15;i>0;--i)
        if(!std::has_single_bit(i)) value=2*value+((word>>(i-1))&1);
    return value;
}

using Cells=std::array<uint8_t,grid*grid>;
bool identify(const Cells& cells,int turn,Tag& tag) {
    unsigned words[4]{};
    for(int y=0;y<grid;++y) for(int x=0;x<grid;++x) {
        int u=x,v=y;
        if(turn&1) {u=grid-1-y;v=x;}
        if(turn&2) {u=grid-1-u;v=grid-1-v;}
        words[2*(y%2)+x%2]|=cells[v*grid+u]<<(4*(y/2)+x/2);
    }
    tag.checksum=0;
    for(int i=0;i<4;++i) {
        const auto message=correct(words[i]);
        if(!message || (*message>>10)!=unsigned(i==0)) return false;
        const int id=(*message>>8)&3;
        if(i && id!=tag.corner) return false;
        tag.corner=id;
        tag.checksum|=(*message&255u)<<(8*i);
    }
    return true;
}

struct Image {
    const uint8_t* data;
    int w,h,stride;
    int at(int x,int y) const {return data[size_t(y)*stride+x];}
    int sample(double x,double y) const {
        if(!(x>=0 && x<w && y>=0 && y<h)) return -1;
        return at(int(x),int(y));
    }
};

// Refine a contour chord using actual subpixel threshold crossings. A
// straight edge remains straight under perspective. Regress along the
// longer axis, avoiding the two corner pixels shared by adjacent edges.
struct Line {double a,b,c;};
bool edge(const Image& im,V2 p,V2 q,Line& line) {
    const bool steep=std::abs(q.y-p.y)>std::abs(q.x-p.x);
    if(steep) {std::swap(p.x,p.y);std::swap(q.x,q.y);}
    const double length=std::abs(q.x-p.x);
    if(length<14) return false;
    const double slope=(q.y-p.y)/(q.x-p.x);
    const int direction=((q.x>p.x)!=steep)?1:-1;
    const int begin=int(std::min(p.x,q.x)+length*.09);
    const int end=int(std::max(p.x,q.x)-length*.09);
    int count=0;
    double sx=0,sy=0,sxx=0,sxy=0;
    for(int x=begin;x<=end;++x) {
        const double expected=p.y+(x+.5-p.x)*slope;
        const int y=int(expected);
        if(y<3 || y+3>=(steep?im.w:im.h)) continue;
        auto at=[&](int d){return steep?im.at(y+direction*d,x):im.at(x,y+direction*d);};
        int a=at(-3);
        for(int i=-2;i<=2;++i) {
            int b=at(i);
            if(a<128 && b>=128) {
                double cross=y+.5+direction*(i-1+(127.5-a)/(b-a));
                if(std::abs(cross-expected)>2.5) break;
                double u=x+.5;
                sx+=u;sy+=cross;sxx+=u*u;sxy+=u*cross;
                ++count;
                break;
            }
            a=b;
        }
    }
    if(count<.6*(end-begin) || count<6) return false;
    const double m=(sxy*count-sx*sy)/(sxx*count-sx*sx);
    const double c=(sy-m*sx)/count;
    line=steep ? Line{1,-m,c} : Line{-m,1,c};
    return true;
}

bool refine(const Image& im,Quad& quad) {
    Line lines[4];
    for(int i=0;i<4;++i)
        if(!edge(im,quad[i],quad[(i+1)%4],lines[i])) return false;
    for(int i=0;i<4;++i) {
        const auto a=lines[(i+3)%4],b=lines[i];
        const double det=a.a*b.b-a.b*b.a;
        if(std::abs(det)<.15) return false;
        V2 p{(a.c*b.b-a.b*b.c)/det,(a.a*b.c-a.c*b.a)/det};
        if(!(std::hypot(quad[i].x-p.x,quad[i].y-p.y)<4)) return false;
        quad[i]=p;
    }
    return true;
}

// Unit square to quadrilateral. Sample the code in the original eye image,
// without allocating or filtering a rectified copy.
std::optional<Tag> readCode(const Image& im,const Quad& q) {
    const auto [a,b,c,d]=q;
    double dx=b.x-c.x,dy=b.y-c.y,ex=d.x-c.x,ey=d.y-c.y;
    double sx=a.x-b.x+c.x-d.x,sy=a.y-b.y+c.y-d.y;
    double det=dx*ey-dy*ex;
    if(std::abs(det)<1) return {};
    double g=(sx*ey-sy*ex)/det,h=(dx*sy-dy*sx)/det;
    auto sample=[&](double x,double y) {
        double u=x*(1+g),v=y*(1+h),w=markerSide-x-y;
        return im.sample((a.x*w+b.x*u+d.x*v)/(w+u+v),(a.y*w+b.y*u+d.y*v)/(w+u+v));
    };
    // A solid border and an empty inner moat exclude the center QR,
    // player UI and most ordinary rectangles before decoding any data.
    int missed=0;
    for(int i=0;i<grid;++i) {
        const double p=offset(i)+cell*.5;
        for(double t:{rim*.5,markerSide-rim*.5}) {
            const double inner=t<markerSide/2 ? t+rim : t-rim;
            if(sample(p,t)<128 || sample(p,inner)>=128) ++missed;
            if(sample(t,p)<128 || sample(inner,p)>=128) ++missed;
        }
    }
    if(missed>4) return {};
    Cells cells{};
    for(int y=0;y<grid;++y) for(int x=0;x<grid;++x) {
        int light=sample(offset(x)+cell*.5,offset(y)+cell*.5);
        if(light<0) return {};
        cells[grid*y+x]=light>=128;
    }
    std::optional<Tag> result;
    for(int i=0;i<4;++i) {
        Tag tag{};
        if(!identify(cells,i,tag)) continue;
        if(result) return {}; // ambiguous orientation
        for(int k=0;k<4;++k) tag.pixels[k]=q[(k+i)%4];
        result=tag;
    }
    return result;
}

// On a square rim a long diagonal separates the other two vertices. Use
// opposite signed extrema, so the points stay clockwise even under roll.
bool corners(const std::vector<V2>& trace,Quad& q) {
    auto farthest=[&](V2 a) {
        double best=0;
        V2 end=a;
        for(auto p:trace) {
            double dx=p.x-a.x,dy=p.y-a.y;
            double d=dx*dx+dy*dy;
            if(d>best) {best=d;end=p;}
        }
        return end;
    };
    q[0]=farthest(trace.front());
    q[2]=farthest(q[0]);
    double dx=q[2].x-q[0].x,dy=q[2].y-q[0].y;
    double lo=0,hi=0;
    for(auto p:trace) {
        double signedArea=dx*(p.y-q[0].y)-dy*(p.x-q[0].x);
        if(signedArea<lo) {lo=signedArea;q[1]=p;}
        if(signedArea>hi) {hi=signedArea;q[3]=p;}
    }
    return -lo>180 && hi>180 && hi-lo>(dx*dx+dy*dy)*.26;
}
} // namespace

Tags find(const uint8_t* lum,int width,int height,int stride) {
    Tags tags;
    if(width<20 || height<20) return tags;
    const Image im{lum,width,height,stride};
    // A one-pixel dark border lets the contour walk touch a crop boundary.
    const int pitch=width+2;
    const int steps[8]={1,1+pitch,pitch,pitch-1,-1,-1-pitch,-pitch,1-pitch};
    std::vector<uint8_t> mask(size_t(pitch)*(height+2));
    for(int y=0;y<height;++y) {
        auto* row=mask.data()+(y+1)*pitch+1;
        const auto* src=lum+size_t(y)*stride;
        for(int x=0;x<width;++x) row[x]=src[x]>=128;
    }
    std::vector<V2> trace;
    // Bound work even on noisy textures and long, non-closing contours.
    int remaining=width*height;
    for(int y=1;y<=height;y+=4) for(int x=1;x<=width;++x) {
        const int start=y*pitch+x;
        if(mask[start]!=1 || mask[start-1]) continue;
        trace.clear();
        int current=start,back=4;
        do {
            mask[current]=2;
            trace.push_back({current%pitch-.5,current/pitch-.5});
            int i=1;
            while(i<=8 && !mask[current+steps[(back+i)&7]]) ++i;
            if(i>8) break;
            int next=(back+i)&7;
            current+=steps[next];
            back=((next&6)+6)&7;
            if(--remaining<=0) return tags;
        } while(current!=start && trace.size()<size_t(4*(width+height)));
        if(current!=start || trace.size()<55) continue;
        Quad quad{};
        if(!corners(trace,quad) || !refine(im,quad)) continue;
        if(auto tag=readCode(im,quad)) {
            if(!tags.empty() && tag->checksum!=tags.front().checksum) return {};
            if(std::any_of(tags.begin(),tags.end(),[&](const Tag& t){return t.corner==tag->corner;})) return {};
            tags.push_back(*tag);
        }
    }
    return tags;
}
} // namespace anchor::fiducial
