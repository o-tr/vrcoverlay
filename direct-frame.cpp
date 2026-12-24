#include "anchor.h"
#include "url-policy.h"
#include <BitMatrix.h>
#include <qrcode/QRErrorCorrectionLevel.h>
#include <qrcode/QRWriter.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace anchor {

bool validDirect(const std::string& url) {
    return url.starts_with("https://") && url.size()>=10 && url.size()<=UrlPolicy::maxUrl &&
           url.find_first_of("\\\"@")==url.npos &&
           std::all_of(url.begin(),url.end(),[](unsigned char c){return c>32 && c<=126;});
}

// A checksum binds the four clocks to the URL in the same image. It is
// never resolved through a database and cannot authorize opening a page.
static uint32_t checksumValue(const std::string& url) {
    uint32_t value=2166136261u;
    for(unsigned char c:url) value=(value^c)*16777619u;
    return value;
}

std::string boardChecksum(const std::string& url) {
    char hex[9];
    std::snprintf(hex,sizeof hex,"%08X",static_cast<unsigned>(checksumValue(url)));
    return hex;
}

static std::string markerText(int corner,int second,uint32_t checksum) {
    const uint64_t clock=(markerMagic*4+corner)*86400+second;
    char text[18];
    std::snprintf(text,sizeof text,"%017llu",static_cast<unsigned long long>(clock<<32|checksum));
    return text;
}

std::string markerText(int corner,int second,const std::string& url) {
    return markerText(corner,second,checksumValue(url));
}

static void drawQR(std::vector<uint8_t>& pixels,const ZXing::BitMatrix& qr,int x,int y) {
    constexpr int size=markerModule;
    for(int row=0;row<qr.height();++row) for(int col=0;col<qr.width();++col)
        if(qr.get(col,row)) for(int i=0;i<size;++i)
            std::fill_n(pixels.data()+(y+row*size+i)*frameW+x+col*size,size,uint8_t(0));
}

DirectMovie::DirectMovie(const std::string& url) {
    if(!validDirect(url)) throw std::invalid_argument("Invalid QR movie URL");
    checksum=checksumValue(url);
    // A play button or spinner can cover the center. Keep high error correction.
    const auto center=ZXing::QRCode::Writer().setErrorCorrectionLevel(ZXing::QRCode::ErrorCorrectionLevel::High)
        .setMargin(0).encode(url,0,0);
    const int n=center.width();
    if(n!=center.height() || n<21 || n>57) throw std::runtime_error("QR size mismatch");
    constexpr int middle=(markerTop+frameH-markerBottom)/2;
    background.assign(frameW*frameH,255);
    drawQR(background,center,(frameW-n*markerModule)/2,middle-n*markerModule/2);
}

void directFrame(std::vector<uint8_t>& pixels,const std::string& url,int second) {
    DirectMovie(url).render(pixels,second);
}

// The URL is constant and lives only in the center. Clockwise A..D stay
// at QR version 2 regardless of the length of the URL. Players put their
// title at the top and controls at the bottom, so the markers keep clear of
// both, and every code uses the highest error correction.
//
// Every marker module is one 8x8 H.264 transform block. Off that grid the
// movie grows about ten times, even at a lower resolution. A fixed mask also
// keeps most modules unchanged from one second to the next.
void DirectMovie::render(std::vector<uint8_t>& pixels,int second) const {
    constexpr int width=frameW,height=frameH,module=markerModule,margin=markerMargin,side=markerSide;
    static_assert(width%module==0 && height%module==0 && margin%module==0 &&
                  markerTop%module==0 && markerBottom%module==0);
    if(second<0 || second>=86400) throw std::invalid_argument("Invalid QR movie frame");
    pixels=background;
    auto fill=[&](int x,int y,int w,int h){
        for(int row=y;row<y+h;++row) std::fill_n(pixels.data()+row*width+x,w,uint8_t(0));
    };
    using ZXing::QRCode::ErrorCorrectionLevel;
    for(int i=0;i<4;++i) {
        auto qr=ZXing::QRCode::Writer().setErrorCorrectionLevel(ErrorCorrectionLevel::High)
            .setVersion(2).setMaskPattern(3).setMargin(0).encode(markerText(i,second,checksum),0,0);
        if(qr.width()!=25 || qr.height()!=25) throw std::runtime_error("QR size mismatch");
        drawQR(pixels,qr,i==1||i==2 ? width-margin-side : margin,i>=2 ? height-markerBottom-side : markerTop);
    }

    // Seven segments on a 4 pixel grid, below the quiet zone of the center.
    constexpr int segments[]={0x3f,0x06,0x5b,0x4f,0x66,0x6d,0x7d,0x07,0x7f,0x6f};
    constexpr int u=4,y=536;
    char clock[16];
    std::snprintf(clock,sizeof clock,"%02d:%02d:%02d",second/3600,second/60%60,second%60);
    int x=width/2-17*u;
    for(char ch:std::string_view(clock)) {
        if(ch==':') {
            fill(x,y+2*u,u,u); fill(x,y+4*u,u,u);
            x+=2*u;
            continue;
        }
        int bits=segments[ch-'0'];
        if(bits&1) fill(x,y,4*u,u);
        if(bits&2) fill(x+3*u,y,u,4*u);
        if(bits&4) fill(x+3*u,y+3*u,u,4*u);
        if(bits&8) fill(x,y+6*u,4*u,u);
        if(bits&16) fill(x,y+3*u,u,4*u);
        if(bits&32) fill(x,y,u,4*u);
        if(bits&64) fill(x,y+3*u,4*u,u);
        x+=5*u;
    }
}
} // namespace anchor
