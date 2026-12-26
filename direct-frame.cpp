#include "anchor.h"
#include "fiducial.h"
#include "url-policy.h"
#include <BitMatrix.h>
#include <qrcode/QRErrorCorrectionLevel.h>
#include <qrcode/QRWriter.h>
#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace anchor {

bool validDirect(const std::string& url) {
    return url.starts_with("https://") && url.size()>=10 && url.size()<=UrlPolicy::maxUrl &&
           url.find_first_of("\\\"@")==url.npos &&
           std::all_of(url.begin(),url.end(),[](unsigned char c){return c>32 && c<=126;});
}

// A checksum binds the four markers to the URL in the same image. It is
// never resolved through a database and cannot authorize opening a page.
uint32_t boardChecksum(const std::string& url) {
    uint32_t value=2166136261u;
    for(unsigned char c:url) value=(value^c)*16777619u;
    return value;
}

static void drawQR(std::vector<uint8_t>& pixels,const ZXing::BitMatrix& qr,int x,int y) {
    for(int row=0;row<qr.height();++row) for(int col=0;col<qr.width();++col)
        for(int i=0;i<markerModule;++i)
            std::fill_n(pixels.data()+(y+row*markerModule+i)*frameW+x+col*markerModule,markerModule,uint8_t(qr.get(col,row)?255:0));
}

static int drawCenter(std::vector<uint8_t>& pixels,const std::string& text) {
    const auto center=ZXing::QRCode::Writer().setMaskPattern(3)
        .setErrorCorrectionLevel(ZXing::QRCode::ErrorCorrectionLevel::Low)
        .setMargin(0).encode(text,0,0);
    const int n=center.width();
    if(n!=center.height() || n<21 || n>maxClockModules) throw std::runtime_error("QR size mismatch");
    // A QR side is odd. Round its origin down to the 2 px grid used by VP8.
    const int half=n*markerModule/2;
    drawQR(pixels,center,(frameW/2-half)&~1,(clockCenter-half)&~1);
    return n;
}

DirectMovie::DirectMovie(const std::string& url):background(frameW*frameH,0) {
    if(!validDirect(url)) throw std::invalid_argument("Invalid QR movie URL");
    const auto id=boardChecksum(url);
    for(int i=0;i<4;++i) fiducial::draw(background,i,id);
    // Lowercase https:// forces byte mode. Version, length, mask and padding
    // stay fixed. QR parity and interleaving are linear over XOR, so the
    // independent changes for five decimal digits combine exactly.
    static_assert(markerModule==2 && frameW%2==0 && frameH%2==0 && sizeof(qrPrefix)==4);
    std::string text=std::string(qrPrefix)+"00000:"+url;
    const auto modules=drawCenter(background,text);
    // Center the wordmark in the space below the clock. The columns
    // beneath the tracking markers remain black at every QR version.
    constexpr std::string_view logo=
#include "generator/shared/movie-footer.inc"
    ;
    constexpr int rows=7,cols=int(logo.size())/rows;
    constexpr int left=(frameW/2-cols)&~1;
    static_assert(logo.size()==rows*cols && left>=markerMargin+markerSide+4*markerModule);
    const int bottom=clockCenter-1+modules;
    const int top=std::max(bottom+4*markerModule,((bottom+frameH-2*rows)/2)&~1);
    for(size_t i=0;i<logo.size();++i) if(logo[i]=='#') {
        auto p=background.data()+(top+(i/cols)*2)*frameW+left+(i%cols)*2;
        p[0]=p[1]=p[frameW]=p[frameW+1]=255;
    }
    std::vector<uint8_t> variant;
    for(int place=0;place<5;++place) {
        for(int digit=1;digit<=9;++digit) {
            text[7-place]=char('0'+digit);
            variant=background;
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
