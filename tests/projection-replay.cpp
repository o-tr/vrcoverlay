#include "anchor.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <iomanip>
#include <stdexcept>
using namespace anchor;

namespace {
constexpr int side=1600;

// Independent reference renderer, using the measured lens tangents and IPD.
// Deliberately independent of the production pixel <-> ray conversion.
struct Lens {
    double x,left,right,lower,upper;
    V2 project(V3 point) const {
        double sx=(point.x-x)/-point.z, sy=point.y/-point.z;
        return {side*(sx-left)/(right-left),side*(upper-sy)/(upper-lower)};
    }
    V3 ray(int col,int row) const {
        return {std::lerp(left,right,(col+.5)/side),
                std::lerp(upper,lower,(row+.5)/side),-1};
    }
};
constexpr Lens lenses[2]={
    {-.035,-1.4248,.906243,-1.33185,.967173},
    { .035,-.918893,1.40317,-1.35472,.950045}
};
constexpr V2 corners[]={{-.5,.28125},{.5,.28125},{.5,-.28125},{-.5,-.28125}};
struct View {
    const char* name;
    double depth,yaw,pitch,shift;
    Pose screen() const {
        V3 x{cos(yaw),0,-sin(yaw)};
        V3 y{sin(yaw)*sin(pitch),cos(pitch),cos(yaw)*sin(pitch)};
        return {{{shift,1.3,-depth},x,y,cross(x,y)},8.45};
    }
};
constexpr View views[]={
    {"near",7.5,0,0,0},
    {"front",10,0,0,0},
    {"left",10,-.45,-.08,-.7},
    {"right",10,.45,.08,.7},
    {"oblique",10,-.70,.10,1.0},
    {"mid",12,-.32,0,.3},
    {"far",15,-.16,0,0},
    {"distant",18,0,0,0},
    {"distant-angled",18,-.45,.05,.7},
    {"limit-22",22,0,0,0},
    {"limit-26",26,0,0,0},
    {"limit-30",30,0,0,0}
};
uint8_t bilinear(const std::vector<uint8_t>& image,int w,int h,double x,double y) {
    x=std::clamp(x-.5,0.,double(w-1));y=std::clamp(y-.5,0.,double(h-1));
    int i=int(x),j=int(y),next=std::min(i+1,w-1);
    auto row=[&](int n) {return std::lerp(double(image[n*w+i]),double(image[n*w+next]),x-i);};
    return uint8_t(std::lerp(row(j),row(std::min(j+1,h-1)),y-j)+.5);
}
Tags observe(const std::vector<uint8_t>& movie,int w,int h,const Lens& lens,const Pose& pose) {
    std::vector<uint8_t> eye(side*side,40);
    const auto& m=pose.plane;
    auto origin=V3{lens.x,0,0}-m.o;
    double k=-dot(origin,m.z);
    int x0=side,y0=side,x1=0,y1=0;
    for(auto c:corners) {
        auto p=lens.project(pose.point(c));
        x0=std::min(x0,std::max(0,int(p.x)-1));x1=std::max(x1,std::min(side,int(p.x)+2));
        y0=std::min(y0,std::max(0,int(p.y)-1));y1=std::max(y1,std::min(side,int(p.y)+2));
    }
    for(int j=y0;j<y1;++j) for(int i=x0;i<x1;++i) {
        auto d=lens.ray(i,j);
        auto q=origin+d*(k/dot(d,m.z));
        double u=w*(.5+dot(q,m.x)/pose.width),v=h*.5-w*dot(q,m.y)/pose.width;
        if(u>=0 && u<w && v>=0 && v<h) eye[j*side+i]=bilinear(movie,w,h,u,v);
    }
    return decode(eye.data(),side,side,side);
}
struct Result {
    int frames{},both{},solved{},accurate{};
    double worst{},maxWidthPct{},afterMove{};
};
}

int main(int argc,char** argv) try {
    if(argc!=4) throw std::runtime_error("projection-replay EXPECTED_URL STEP_SECONDS FRAME_COUNT");
    // Project the native grid directly to avoid artificially sharpening QR modules.
    constexpr int w=frameW,h=frameH;
    const int step=std::stoi(argv[2]),n=std::stoi(argv[3]);
    if(n<1 || step<1) return 2;
    Stereo cams;
    for(int i=0;i<2;++i) {
        auto& l=lenses[i];
        cams[i]=Camera::fromOpenVR({{l.x,0,0}},l.left,l.right,l.lower,l.upper,side,side);
    }
    _setmode(_fileno(stdin),_O_BINARY);
    std::vector<uint8_t> pixels(w*h);
    Result results[std::size(views)]{};
    for(int i=0;i<n;++i) {
        if(fread(pixels.data(),1,pixels.size(),stdin)!=pixels.size()) throw std::runtime_error("Incomplete frame");
        for(size_t j=0;j<std::size(views);++j) {
            auto& r=results[j];
            auto truth=views[j].screen();
            // Change the subpixel sampling pattern between movie frames.
            truth.plane.o.x+=.08*sin(.73*i);
            truth.plane.o.y+=.05*cos(1.33*i);
            Observations marks{observe(pixels,w,h,lenses[0],truth),observe(pixels,w,h,lenses[1],truth)};
            ++r.frames;
            r.both+=marks[0].size()==4 && marks[1].size()==4;
            auto fit=solve(cams,marks);
            if(!fit) continue;
            if(fit->url!=argv[1] || fit->second!=i*step || !fit->stereo)
                throw std::runtime_error("Incorrect decoded board");
            ++r.solved;
            double worst=0;
            for(auto& lens:lenses) for(auto corner:corners) {
                auto expected=lens.project(truth.point(corner));
                auto estimate=lens.project(fit->pose.point(corner));
                worst=std::max(worst,std::hypot(expected.x-estimate.x,expected.y-estimate.y));
                V3 shift{.25,.05,.10};
                expected=lens.project(truth.point(corner)-shift);
                estimate=lens.project(fit->pose.point(corner)-shift);
                r.afterMove=std::max(r.afterMove,std::hypot(expected.x-estimate.x,expected.y-estimate.y));
            }
            r.accurate+=worst<=5.0;
            r.worst=std::max(r.worst,worst);
            r.maxWidthPct=std::max(r.maxWidthPct,100*std::abs(fit->pose.width/truth.width-1));
        }
    }
    if(std::getchar()!=EOF) throw std::runtime_error("Extra frames");
    bool pass=true;
    std::cout<<"case,depth_m,yaw_deg,frames,all_eight,solved,within_5px,worst_corner_px,worst_width_pct,worst_after_move_px\n";
    std::cout<<std::fixed<<std::setprecision(3);
    for(size_t i=0;i<std::size(views);++i) {
        auto& r=results[i];
        auto& v=views[i];
        std::cout<<v.name<<','<<v.depth<<','<<v.yaw*180/3.14159265<<','<<r.frames<<','<<r.both
                 <<','<<r.solved<<','<<r.accurate<<',';
        if(r.solved) std::cout<<r.worst<<','<<r.maxWidthPct<<','<<r.afterMove;
        else std::cout<<",,";
        std::cout<<'\n';
        if(v.depth<=10 && std::abs(v.yaw)<.5 && r.accurate!=n) pass=false;
    }
    return pass?0:1;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
