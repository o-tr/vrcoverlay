#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "vendor/openvr.h"

namespace anchor {

// The entire board is 16:9. All world units below are metres, screen-local
// coordinates use one board width as the unit. +Y up and -Z forward in OpenVR.
constexpr int W=1920,H=1080;
// Native WebM frame. The logical board above is independent of the HMD render size.
constexpr int frameW=256,frameH=144;
constexpr int clockCenter=frameH/2;
constexpr int maxClockModules=41;
constexpr char qrPrefix[]="V9:";
struct V2 { double x{},y{}; };
struct V3 {
    double x{},y{},z{};
    V3 operator+(V3 b) const {return {x+b.x,y+b.y,z+b.z};}
    V3 operator-(V3 b) const {return {x-b.x,y-b.y,z-b.z};}
    V3 operator*(double a) const {return {x*a,y*a,z*a};}
};
inline double dot(V3 a,V3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
inline V3 cross(V3 a,V3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline double norm(V3 a){return std::sqrt(dot(a,a));}
inline V3 unit(V3 a){return a*(1.0/norm(a));}

struct Transform {
    V3 o{},x{1,0,0},y{0,1,0},z{0,0,1};
    V3 rotate(V3 p) const {return x*p.x+y*p.y+z*p.z;}
    V3 unrotate(V3 p) const {return {dot(x,p),dot(y,p),dot(z,p)};}
    V3 apply(V3 p) const {return o+rotate(p);}
    Transform operator*(const Transform& b) const {
        return {apply(b.o),rotate(b.x),rotate(b.y),rotate(b.z)};
    }
    vr::HmdMatrix34_t matrix() const;
    static Transform from(const vr::HmdMatrix34_t& m);
};

struct Pose {
    Transform plane;
    double width{};
    V3 point(V2 uv) const {return plane.o+(plane.x*uv.x+plane.y*uv.y)*width;}
};
struct Camera {
    Transform eye; // eye to head
    double left=-1,right=1,top=-1,bottom=1;
    int width=0,height=0;
    // The last two IVRSystem::GetProjectionRaw tangents are measured in
    // eye-space (+Y up), while image rows run from the top down.
    static Camera fromOpenVR(Transform eye,double left,double right,double lower,double upper,
                             int width,int height) {
        return {eye,left,right,-upper,-lower,width,height};
    }
    V2 project(V3 p) const;
    V2 slope(V2 pixel) const;
};
using Stereo=std::array<Camera,2>;
// Static marker positions on the logical board, clockwise from the upper left.
struct Layout {
    double left,top,bottom,size; // marker centers; the right side mirrors the left
    constexpr V2 center(int marker) const {
        return {marker==1||marker==2?W-left:left,marker>=2?bottom:top};
    }
};
constexpr int markerModule=2,markerMargin=8,markerTop=14,markerBottom=22,markerSide=50;
constexpr double boardScale=double(W)/frameW;
static_assert(W*frameH==H*frameW);
constexpr Layout layout{
    (markerMargin+markerSide/2)*boardScale,(markerTop+markerSide/2)*boardScale,
    (frameH-markerBottom-markerSide/2)*boardScale,markerSide*boardScale};
inline V2 local(double px,double py) {return {(px-W*0.5)/W,(H*0.5-py)/W};}
inline V2 feature(int marker,int corner) {
    const auto c=layout.center(marker);
    const double size=layout.size;
    return local(c.x+(corner==1||corner==2?1:-1)*size/2,
                 c.y+(corner>=2?1:-1)*size/2);
}

struct Tag {
    int corner{},second{-1};
    std::array<V2,4> pixels{};
    std::string url; // empty if the center is temporarily hidden
    uint32_t checksum{};
};
using Tags=std::vector<Tag>;
using Observations=std::array<Tags,2>;
struct Estimate {
    Pose pose;
    double rms{};
    int markers{},second{};
    bool stereo{};
    std::string url;
};

bool validDirect(const std::string& url);
uint32_t boardChecksum(const std::string& url);
class DirectMovie {
    std::vector<uint8_t> background;
    // Changed 2x2 module offsets for each decimal place in the center QR.
    std::array<std::array<std::vector<int>,10>,5> clockChanges;
public:
    explicit DirectMovie(const std::string& url);
    void render(std::vector<uint8_t>& pixels,int second) const;
};
void writeWebM(const std::string& url,int seconds);
void directFrame(std::vector<uint8_t>& pixels,const std::string& url,int second);
// A center alone can update an already known page's clock. It never
// counts as a marker and cannot open a page or change the screen pose.
Tags decode(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl={},
            int* centerOnly=nullptr);
// Stretch the local contrast, for a board dimmed by a player's own overlay.
std::vector<uint8_t> boostContrast(const uint8_t* lum,int width,int height,int stride);
struct Region { int x{},y{},width{},height{}; };
// Retry with more contrast unless the center QR and all four markers were read.
// A region is searched first; the whole image follows if it has under two.
Tags decodeDimmed(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl={},
                  std::optional<Region> region={},int* centerOnly=nullptr);
// Short searches around the four known static symbols. Only valid
// matching corner codes are returned, never a new URL or a clock reading.
Tags readCorners(const uint8_t* lum,int stride,const Camera& view,const Transform& head,
                 const Pose& world,const std::string& lockedUrl);
// Recover a moved board between clock polls without decoding the center QR.
Tags scanCorners(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl);
std::optional<Estimate> solve(const Stereo& cameras,const Observations& observations,
                              double fallbackWidth=0);
// Keep rays in the standing space of each capture. Samples from different
// moments need neither the same head transform nor the same visible corners.
struct CornerSample {
    Camera camera;
    Tag tag;
    uint64_t time;
};
struct ClockSample {
    int second;
    uint64_t time;
};
class CornerHistory {
    std::vector<CornerSample> samples;
    std::optional<Pose> stereoSeed;
    std::optional<ClockSample> lastClock;
    std::string page;
    uint64_t last{},seedTime{};
public:
    std::optional<ClockSample> clockSample() const {return lastClock;}
    // A single corner may constrain translation only after the size and
    // orientation have been established by a wider observation.
    std::optional<Estimate> observe(const Stereo& eyes,const Transform& head,const Observations& obs,
                                    uint64_t time,const Pose* prior=nullptr,double fallbackWidth=0);
};
// Losing the entire board includes turning away, occlusion, and losing
// scene input. An unsteady frame can still prove the board is present.
struct BoardVisibility {
    static constexpr uint64_t hideAfter=10000;
    uint64_t lastSeen{};
    void observe(uint64_t time,const std::string& page,const Observations& obs,bool knownCenter);
    bool expired(uint64_t now,uint64_t delay=hideAfter) const {return now>=lastSeen && now-lastSeen>=delay;}
};
// Estimate only the motion of a measured plane in standing space. Forecasts
// go to the display, never back into the geometric fit or QR search.
class BoardMotion {
    Pose previous{};
    double previousMs{},interval{},span{};
    bool moving=false;
    Pose ahead(double leadMs) const;
    V3 shift{},spin{};
public:
    std::optional<Pose> predict(const Pose& measured,double timeMs,double leadMs);
};

// Stabilize the screen in standing space, never the headset pose. Raw
// observations still feed the motion estimator to avoid delaying a start.
class BoardStability {
    Pose average{};
    Transform lastHead{};
    double lastMs{},settleUntil{};
    bool following=false;
public:
    struct Placement {Pose measured; std::optional<Pose> forecast;};
    std::optional<Placement> select(const Pose& locked,const Pose& sample,
                                    std::optional<Pose> prediction,double timeMs,const Transform& head);
};
std::optional<Region> boardRegion(const Camera& view,const Transform& head,const Pose& world);
std::vector<uint32_t> board(int second,const std::string& url); // BGRA, top down
void writeBitmap(const std::wstring& path,int width,int height,const uint32_t* bgra);

} // namespace anchor
