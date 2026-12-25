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

// A checksum binds the four markers to the URL in the same image. It is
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

static void drawQR(std::vector<uint8_t>& pixels,const ZXing::BitMatrix& qr,int x,int y) {
    for(int row=0;row<qr.height();++row) for(int col=0;col<qr.width();++col)
        if(qr.get(col,row)) for(int i=0;i<markerModule;++i)
            std::fill_n(pixels.data()+(y+row*markerModule+i)*frameW+x+col*markerModule,markerModule,uint8_t(0));
}

static void drawMarker(std::vector<uint8_t>& pixels,int corner,const std::string& text) {
    const auto qr=ZXing::QRCode::Writer().setErrorCorrectionLevel(ZXing::QRCode::ErrorCorrectionLevel::High)
        .setVersion(2).setMaskPattern(3).setMargin(0).encode(text,0,0);
    if(qr.width()!=25 || qr.height()!=25) throw std::runtime_error("QR size mismatch");
    const int x=corner==1||corner==2 ? frameW-markerMargin-markerSide : markerMargin;
    const int y=corner>=2 ? frameH-markerBottom-markerSide : markerTop;
    drawQR(pixels,qr,x,y);
}

static void drawCenter(std::vector<uint8_t>& pixels,const std::string& text) {
    const auto center=ZXing::QRCode::Writer().setMaskPattern(3)
        .setErrorCorrectionLevel(ZXing::QRCode::ErrorCorrectionLevel::High)
        .setMargin(0).encode(text,0,0);
    const int n=center.width();
    if(n!=center.height() || n<21 || n>57) throw std::runtime_error("QR size mismatch");
    // A QR side is odd. Round its origin down to the 2 px grid used by VP8.
    constexpr int middle=(markerTop+frameH-markerBottom)/2;
    const int half=n*markerModule/2;
    drawQR(pixels,center,(frameW/2-half)&~1,(middle-half)&~1);
}

DirectMovie::DirectMovie(const std::string& url):background(frameW*frameH,255) {
    if(!validDirect(url)) throw std::invalid_argument("Invalid QR movie URL");
    const auto id=boardChecksum(url);
    for(int i=0;i<4;++i) drawMarker(background,i,qrPrefix+std::string(1,char('A'+i))+":"+id);
    // Lowercase https:// forces byte mode. Version, length, mask and padding
    // stay fixed. QR parity and interleaving are linear over XOR, so the
    // independent changes for five decimal digits combine exactly.
    static_assert(markerModule==2 && frameW%2==0 && frameH%2==0 && sizeof(qrPrefix)==4);
    std::string text=std::string(qrPrefix)+"00000:"+url;
    const auto corners=background;
    drawCenter(background,text);
    std::vector<uint8_t> variant;
    for(int place=0;place<5;++place) {
        for(int digit=1;digit<=9;++digit) {
            text[7-place]=char('0'+digit);
            variant=corners;
            drawCenter(variant,text);
            for(int y=0;y<frameH;y+=2) for(int x=0;x<frameW;x+=2) {
                const int at=y*frameW+x;
                if(variant[at]!=background[at]) clockChanges[place][digit].push_back(at);
            }
        }
        text[7-place]='0';
    }
}

void directFrame(std::vector<uint8_t>& pixels,const std::string& url,int second) {
    DirectMovie(url).render(pixels,second);
}

void DirectMovie::render(std::vector<uint8_t>& pixels,int second) const {
    if(second<0 || second>=86400) throw std::invalid_argument("Invalid QR movie frame");
    pixels=background;
    for(const auto& place:clockChanges) {
        for(int at:place[second%10]) {
            pixels[at]^=255; pixels[at+1]^=255;
            pixels[at+frameW]^=255; pixels[at+frameW+1]^=255;
        }
        second/=10;
    }
}
} // namespace anchor
