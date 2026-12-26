#pragma once
#include "anchor.h"
#include <bit>

namespace anchor::fiducial {

// Each corner has a continuous light frame, a dark moat and an 8x8 code.
// The two-pixel center gap keeps every edge aligned to the VP8 sample grid.
constexpr int rim=4,cell=4,grid=8;
constexpr int offset(int i) {return 2*rim+i*cell+(i>=grid/2?2:0);}
static_assert(offset(grid-1)+cell+2*rim==markerSide);

// Four interleaved extended Hamming(16,11) words. Each carries one byte of
// the board checksum, the corner number and one bit of an orientation mark.
constexpr uint16_t encode(unsigned message) {
    unsigned word=0,parity=0;
    for(unsigned i=1;i<=15;++i) if(!std::has_single_bit(i)) {
        if(message&1) {word|=1u<<(i-1);parity^=i;}
        message>>=1;
    }
    for(unsigned i=1;i<=8;i*=2) if(parity&i) word|=1u<<(i-1);
    return uint16_t(word|((std::popcount(word)&1)<<15));
}

inline void draw(std::vector<uint8_t>& frame,int corner,uint32_t checksum) {
    const int x=corner==1 || corner==2 ? frameW-markerMargin-markerSide : markerMargin;
    const int y=corner>=2 ? frameH-markerBottom-markerSide : markerTop;
    auto origin=frame.data()+y*frameW+x;
    for(int row=0;row<markerSide;++row) for(int col=0;col<markerSide;++col)
        if(row<rim || col<rim || row>=markerSide-rim || col>=markerSide-rim)
            origin[row*frameW+col]=255;
    uint16_t words[4]{};
    for(int i=0;i<4;++i)
        words[i]=encode(((checksum>>(8*i))&255u)|(corner<<8)|((i==0)<<10));
    for(int r=0;r<grid;++r) for(int c=0;c<grid;++c) {
        const auto word=words[2*(r%2)+c%2];
        if((word>>(4*(r/2)+c/2))&1) {
            auto p=origin+offset(r)*frameW+offset(c);
            for(int j=0;j<cell;++j) for(int i=0;i<cell;++i) p[j*frameW+i]=255;
        }
    }
}

Tags find(const uint8_t* lum,int width,int height,int stride);
} // namespace anchor::fiducial
