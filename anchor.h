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
// Reference movie grid. The 2 px WebM uses one quarter of each dimension.
constexpr int frameW=1024,frameH=576;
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
// Marker positions on the 1920x1080 board. The QR payload tells them apart.
// 0: VRC3 text, movies up to v5. The 888x496 ones are within 3 board pixels.
// 1: 17 digits, v6. Leaves room for player controls at the top and bottom.
// 2: V7 static corners with the clock in the center, same geometry as v6.
struct Layout {
    double left,top,bottom,size; // marker centers; the right side mirrors the left
    constexpr V2 center(int marker) const {
        return {marker==1||marker==2?W-left:left,marker>=2?bottom:top};
    }
};
constexpr int markerModule=8,markerMargin=32,markerTop=56,markerBottom=88,markerSide=25*markerModule;
constexpr double boardScale=double(W)/frameW;
static_assert(W*frameH==H*frameW);
constexpr Layout alignedLayout{
    (markerMargin+markerSide/2)*boardScale,(markerTop+markerSide/2)*boardScale,
    (frameH-markerBottom-markerSide/2)*boardScale,markerSide*boardScale};
constexpr std::array<Layout,3> layouts{{
    {288,288,792,432},
    alignedLayout, // v6
    alignedLayout  // v7, static corners
}};
inline V2 local(double px,double py) {return {(px-W*0.5)/W,(H*0.5-py)/W};}
inline V2 feature(int marker,int corner,int layout=0) {
    const auto c=layouts[layout].center(marker);
    const double size=layouts[layout].size;
    return local(c.x+(corner==1||corner==2?1:-1)*size/2,
                 c.y+(corner>=2?1:-1)*size/2);
}

struct Tag {
    int corner{},second{};
    std::array<V2,4> pixels{};
    std::string url; // empty if the center is temporarily hidden
    std::string checksum;
    int layout{};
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
std::string boardChecksum(const std::string& url);
// Clock text of one v6 marker: 17 digits, short enough
// for 30% error correction in a 25 module QR.
constexpr uint64_t markerMagic=41;
std::string markerText(int corner,int second,const std::string& url);
enum class MovieLayout { cornerClocks, centerClock };
class DirectMovie {
    std::vector<uint8_t> background;
    std::string clockPage;
    // Changed 2x2 module offsets for each decimal place of the compact v7 clock.
    std::vector<std::array<std::vector<int>,10>> clockChanges;
    uint32_t checksum;
    int scale;
public:
    // Compact mode emits one sample per uniform 4x4 tile for the encoder.
    explicit DirectMovie(const std::string& url,bool compact=false,MovieLayout layout=MovieLayout::cornerClocks);
    void render(std::vector<uint8_t>& pixels,int second) const;
};
enum class WebMSize { full, twoPixel };
void writeWebM(const std::string& url,int seconds,MovieLayout layout,WebMSize size);
void directFrame(std::vector<uint8_t>& pixels,const std::string& url,int second);
Tags decode(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl={});
// Stretch the local contrast, for a board dimmed by a player's own overlay.
std::vector<uint8_t> boostContrast(const uint8_t* lum,int width,int height,int stride);
struct Region { int x{},y{},width{},height{}; };
// Decode, and try again with more contrast unless all four clocks were read.
// A region is searched first; the whole image follows if it has under two.
Tags decodeDimmed(const uint8_t* lum,int width,int height,int stride,const std::string& lockedUrl={},
                  std::optional<Region> region={});
std::optional<Estimate> solve(const Stereo& cameras,const Observations& observations,
                              double fallbackWidth=0);
// Infer the desktop view's focal lengths and crop from the last unobstructed
// stereo observation. The desktop may have a different aspect or field of view.
struct Calibration {
    Camera camera;
    double rms{};
};
std::optional<Calibration> calibrate(const Stereo& eyes,const Estimate& fit,
                                     const Tags& desktop,int width,int height);
// Where the board should appear in the calibrated desktop image.
std::optional<Region> boardRegion(const Camera& desktop,const Transform& head,const Pose& world);
std::vector<uint32_t> board(int second,const std::string& url); // BGRA, top down
void writeBitmap(const std::wstring& path,int width,int height,const uint32_t* bgra);

} // namespace anchor
