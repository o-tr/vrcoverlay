#pragma once
#include "anchor.h"
#include <algorithm>
#include <array>
#include <cstdint>

namespace scene_feed {
// SteamVR can leave an unrendered margin to the right and below both
// eyes. Accept a shorter extent only at a common, straight cutoff in
// multiple independent scan lines. A dark or irregular image is ambiguous.
struct Bounds {
    static constexpr int lines=32;
    using Edges=std::array<uint32_t,lines>;
    unsigned width{},height{};
    bool operator==(const Bounds&) const=default;
    bool contains(Bounds other) const {
        return other.width && other.height && other.width<=width && other.height<=height;
    }

    static unsigned extent(unsigned size,unsigned previous,const Edges& left,const Edges& right) {
        const auto a=*std::max_element(left.begin(),left.end());
        const auto b=*std::max_element(right.begin(),right.end());
        if(a==size || b==size) return size;
        if(a && a==b && a<size &&
           std::count(left.begin(),left.end(),a)>=lines/4 &&
           std::count(right.begin(),right.end(),a)>=lines/4) return a;
        return std::max(a,b)>previous?size:previous;
    }
};

// SteamVR can retain old pixels beyond the new view. The recommendation
// is a hypothesis, not a crop instruction. A front-facing screen can fit
// both sizes equally well at different depths, so prefer a match to the
// last known world pose when available.
inline std::optional<Bounds> calibratedView(Bounds full,Bounds hint,const anchor::Stereo& cameras,
                                            const anchor::Observations& obs,const anchor::Transform& head,
                                            const anchor::Pose* prior) {
    if(!full.contains(hint) || obs[0].size()<2 || obs[1].size()<2) return {};
    struct Error { double fit=1e9,previous=1e9; };
    auto measure=[&](Bounds size) -> Error {
        auto eyes=cameras;
        for(auto& eye:eyes) {
            eye.width=int(std::lround(double(eye.width)*size.width/full.width));
            eye.height=int(std::lround(double(eye.height)*size.height/full.height));
            if(eye.width<1 || eye.height<1) return {};
        }
        auto result=anchor::solve(eyes,obs);
        if(!result || !result->stereo || result->rms>1.25) return {};
        Error error{result->rms};
        if(prior) {
            double distance=0;
            for(int i=0;i<2;++i) {
                eyes[i].eye=head*eyes[i].eye;
                for(const auto& tag:obs[i]) for(int k=0;k<4;++k) {
                    const auto q=prior->point(anchor::feature(tag.corner,k));
                    if(eyes[i].eye.unrotate(q-eyes[i].eye.o).z>=-.01) return error;
                    const auto p=eyes[i].project(q);
                    distance=std::max(distance,std::hypot(p.x-tag.pixels[k].x,p.y-tag.pixels[k].y));
                }
            }
            error.previous=distance;
        }
        return error;
    };
    const auto a=measure(full),b=measure(hint);
    if(std::min(a.fit,b.fit)>1.25) return {};
    if(std::min(a.previous,b.previous)<4) return b.previous<a.previous?hint:full;
    return b.fit<a.fit?hint:full;
}
}
