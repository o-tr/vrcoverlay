#include "anchor.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace anchor {
namespace {
using Bytes=std::vector<uint8_t>;
#include "vp8-prob.inc"

// VP8 boolean range coder (RFC 6386 section 7). Emit a byte for every
// eight renormalizations, carrying back into the previous bytes as needed.
struct Partition {
    Bytes data;
    unsigned low=0,range=255,shift=0;
    void bit(bool one,unsigned prob=128) {
        unsigned split=1+(((range-1)*prob)>>8);
        if(one) {low+=split;range-=split;}
        else range=split;
        if(range<128) {
            // At most seven shifts are needed, so at most one byte is ready.
            const unsigned bits=8-std::bit_width(range);
            range<<=bits;
            if(shift+bits>=8) {
                low<<=8-shift;
                if(low>=65536) {
                    size_t i=data.size();
                    while(i && data[i-1]==255) data[--i]=0;
                    if(!i) throw std::runtime_error("VP8 range overflow");
                    ++data[i-1];
                }
                data.push_back(uint8_t(low>>8));
                shift=shift+bits-8;
                low=(low&255)<<shift;
            } else {
                low<<=bits;
                shift+=bits;
            }
        }
    }
    void literal(unsigned value,int n) {
        while(n) bit((value>>--n)&1);
    }
    void finish() {literal(0,32);}
};

// Both modes use the same probabilities for all three neighbour contexts.
// Full size needs only Y2. At 2 px per module the 4x4 blocks carry their
// own DC and AC coefficients (type 3), mostly in the first five positions.
constexpr int y2Prob[11]={48,90,1,1,128,128,1,1,170,10,230};
constexpr int bandOf[]={0,1,2,3,6,4,5,6,6,6,6,6,6,6,6,7};
constexpr int y1Prob[8][11]={
    {164,65,2,2,96,128,2,128,250,6,240},
    {75,76,2,2,96,128,2,128,250,6,240},
    {65,70,2,2,96,128,2,128,250,6,240},
    {72,252,30,35,96,128,75,128,224,25,240},
    {245,92,30,35,96,128,75,128,224,25,240},
    {20,92,30,35,96,128,75,128,224,25,240},
    {5,14,5,6,96,128,12,128,232,20,240},
    {32,28,30,35,96,128,75,128,224,25,240}
};
Partition header(bool key,bool small) {
    Partition p;
    if(key) p.literal(0,2); // BT.601, normal clamping
    p.literal(0,14); // no segmentation, loop filter or token partitioning
    if(small) {
        p.literal(127,7); // Y1 dequantizers 157 (DC) and 284 (AC)
        p.literal(0,5);
    } else {
        p.literal(59,7);
        p.literal(0,2); // Y1 DC, Y2 DC
        p.bit(true); p.literal(1,4); p.bit(false); // Y2 AC delta +1
        p.literal(0,2); // UV DC, AC
    }
    if(!key) p.literal(0,8); // no golden/alternate refresh, copy or bias
    p.bit(true); // retain entropy tables
    if(!key) p.bit(true); // refresh last
    for(int type=0;type<4;++type) for(int band=0;band<8;++band)
        for(int ctx=0;ctx<3;++ctx) for(int node=0;node<11;++node) {
            bool eob=(!small && type==0 && band==1) || (type==2 && band==0);
            bool update=key && (type==(small?3:1) || (eob && node==0 && ctx==0));
            p.bit(update,updateProb[type][band][ctx][node]);
            if(update) p.literal(eob ? 255 : (small?y1Prob[band]:y2Prob)[node],8);
        }
    p.bit(true); p.literal(small?(key?255:24):(key?70:4),8); // mb_no_coeff_skip
    if(!key) {
        p.literal(1,8); p.literal(255,8); p.literal(128,8); // intra, last, golden
        p.literal(0,2); // unchanged intra modes
        constexpr int mv[2][19]={
            {237,246,253,253,254,254,254,254,254,254,254,254,254,254,250,250,252,254,254},
            {231,243,245,253,254,254,254,254,254,254,254,254,254,254,251,251,254,254,254}};
        for(auto& component:mv) for(int prob:component) p.bit(false,prob);
    }
    return p;
}

// Walsh-Hadamard transform of four rows or columns, in VP8 order.
void walsh(int* v,int s) {
    int a=v[0]+v[3*s],b=v[s]+v[2*s],c=v[s]-v[2*s],d=v[0]-v[3*s];
    v[0]=a+b;v[s]=d+c;v[2*s]=a-b;v[3*s]=d-c;
}

template<bool small>
void coefficients(Partition& p,const int* v) {
    constexpr int scan[]={0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15};
    constexpr int extra[][11]={{165,145},{173,148,140},{176,155,140,135},
        {180,157,141,134,130},{254,254,243,230,196,177,153,140,133,130,129}};
    constexpr int base[]={7,11,19,35,67};
    int n=16;
    while(n && !v[scan[n-1]]) --n;
    bool zero=false;
    for(int i=0;i<n;++i) {
        const auto& prob=small?y1Prob[bandOf[i]]:y2Prob;
        if(!zero) p.bit(true,prob[0]);
        const int value=v[scan[i]],m=std::abs(value);
        zero=!m;
        p.bit(!zero,prob[1]);
        if(zero) continue;
        p.bit(m>1,prob[2]);
        if(m>1) p.bit(m>4,prob[3]);
        if(m<=4) {
            if(m>1) p.bit(m>2,prob[4]);
            if(m>2) p.bit(m==4,prob[5]);
        } else {
            p.bit(m>=11,prob[6]);
            if(m<11) p.bit(m>=7,prob[7]);
            else {
                p.bit(m>=35,prob[8]);
                if(m<35) p.bit(m>=19,prob[9]);
                else p.bit(m>=67,prob[10]);
            }
            if(m<7) p.bit(m==6,159);
            else {
                const int cat=m<11?0:m<19?1:m<35?2:m<67?3:4;
                const int count=cat==4?11:cat+2;
                for(int j=0;j<count;++j) p.bit(((m-base[cat])>>(count-j-1))&1,extra[cat][j]);
            }
        }
        p.bit(value<0);
    }
    if(n<16) p.bit(false,small?y1Prob[bandOf[n]][0]:y2Prob[0]);
}

constexpr int stride=frameW/4;
static_assert(frameW%16==0 && frameH%16==0);
// Luma 20 and 236 are represented as 0 and 8 in units of 27.
// Their top/left edge mean is exact in these units, including 128 at
// the image origin. Y2 dequantizers are both 108, so 4*27/108 = 1.
// Every 4x4 tile has zero AC. Chroma stays at neutral 128.
int prediction(const uint8_t* tile,int x,int y) {
    if(!x && !y) return 4;
    int whites=0;
    if(x) for(int i=0;i<4;++i) whites+=tile[i*stride-1]!=0;
    if(y) for(int i=0;i<4;++i) whites+=tile[i-stride]!=0;
    return x && y ? whites : whites*2;
}

void fullBlocks(Partition& mode,Partition& residual,const Bytes& image,const Bytes& last,bool key) {
    for(int y=0;y<frameH/16;++y) for(int x=0;x<frameW/16;++x) {
        int offset=4*(y*stride+x);
        const auto* tile=image.data()+offset;
        int v[16];
        bool skip=true;
        if(!key) {
            for(int row=0;row<4 && skip;++row)
                skip=std::memcmp(tile+row*stride,last.data()+offset+row*stride,4)==0;
        }
        if(key || !skip) {
            int dc=key?prediction(tile,x,y):0;
            for(int i=0;i<16;++i) {
                int k=(i/4)*stride+i%4;
                v[i]=(tile[k]?8:0)-(key?dc:(last[offset+k]?8:0));
                if(v[i]) skip=false;
            }
        }
        mode.bit(skip,key?70:4);
        if(key) {
            mode.bit(true,145);mode.bit(false,156);mode.bit(false,163); // Y DC
            mode.bit(false,142); // UV DC
        } else {
            mode.bit(true,1);mode.bit(false,255); // inter, last frame
            mode.bit(false,x&&y?234:x||y?135:7); // ZEROMV
        }
        if(!skip) {
            for(int i=0;i<4;++i) walsh(v+4*i,1);
            for(int i=0;i<4;++i) walsh(v+i,4);
            coefficients<false>(residual,v);
            for(int i=0;i<24;++i) residual.bit(false,255);
        }
    }
}

using Dct=std::array<int,16>;

// Each quadrant of a 4x4 QR block is one module. DC, horizontal, vertical
// and diagonal terms suffice for every pattern. At q=127 these amplitudes
// give residuals <=-255 or >=255 after the integer IDCT (RFC 6386 sec. 14.4).
// The decoder clips prediction + residual to exactly 0 or 255. Thus the
// same coefficients can overwrite *any* previous pattern without drift.
constexpr auto qrPatterns=[] {
    std::array<Dct,16> table{};
    for(int mask=0;mask<16;++mask) {
        int a=mask&1?1:-1,b=mask&2?1:-1,c=mask&4?1:-1,d=mask&8?1:-1;
        auto level=[](int sum,int single=14) {
            return sum==4?single:sum==-4?-single:sum>0?15:sum<0?-15:0;
        };
        table[mask][0]=level(a+b+c+d);
        table[mask][1]=level(a-b+c-d);
        table[mask][4]=level(a+b-c-d);
        table[mask][5]=level(a-b-c+d,25);
    }
    return table;
}();

// The clock has one-pixel strokes. Project a +/-512 residual onto the VP8
// basis (scaled by 256), leaving room for quantization and integer rounding.
Dct clockPattern(const uint8_t* pixels) {
    constexpr int basis[4][4]={
        {256,256,256,256},{334,139,-139,-334},{256,-256,-256,256},{139,-334,334,-139}
    };
    Dct v{};
    for(int i=0;i<16;++i) {
        int sum=0;
        for(int j=0;j<16;++j) {
            int weight=basis[i/4][j/4]*basis[i%4][j%4];
            sum+=pixels[(j/4)*stride+j%4]?weight:-weight;
        }
        const int divisor=256*(i?284:157);
        v[i]=(sum+(sum<0?-divisor/2:divisor/2))/divisor;
    }
    return v;
}

bool sameBlock(const uint8_t* a,const uint8_t* b,int side) {
    for(int i=0;i<side;++i)
        if(std::memcmp(a+i*stride,b+i*stride,side)!=0) return false;
    return true;
}

bool moduleGrid(const uint8_t* tile) {
    for(int row:{0,2}) {
        auto p=tile+row*stride;
        if(p[0]!=p[1] || p[2]!=p[3] || std::memcmp(p,p+stride,4)!=0) return false;
    }
    return true;
}

// With B_DC_PRED a uniform top and left edge reproduce a solid tile for free.
// Do not rely on the decoder's padding at the edges of a keyframe.
bool predictedSolid(const uint8_t* tile) {
    for(int i=0;i<4;++i) {
        if(tile[i-stride]!=tile[0] || tile[i*stride-1]!=tile[0]) return false;
    }
    return true;
}

void smallBlocks(Partition& mode,Partition& residual,const Bytes& image,const Bytes& last,bool key) {
    static_assert(frameW%64==0 && frameH%64==0 && markerModule==8);
    constexpr int cols=frameW/64,rows=frameH/64;
    bool split[rows+1][cols+1]{};
    for(int y=0;y<rows;++y) for(int x=0;x<cols;++x) {
        const int start=16*(y*stride+x);
        const bool skip=!key && sameBlock(image.data()+start,last.data()+start,16);
        mode.bit(skip,key?255:24);
        if(key) {
            mode.bit(false,145); // B_PRED: independent 4x4 DC coefficients
            for(int i=0;i<16;++i) mode.bit(false,231); // B_DC_PRED
            mode.bit(false,142); // neutral UV
        } else {
            mode.bit(true,1);mode.bit(false,255); // last frame
            mode.bit(!skip,x&&y?234:x||y?135:7);
            if(skip) continue; // ZEROMV, no residual
            // SPLITMV keeps DC local to each changed 4x4. Both 16x8
            // partitions inherit zero motion; no motion search is needed.
            constexpr int splitProb[]={143,107,68,65,34,28};
            int context=2*(split[y][x+1]+split[y+1][x])+split[y][x];
            mode.bit(true,1);mode.bit(true,1);mode.bit(true,splitProb[context]);
            mode.bit(true,110);mode.bit(true,111);mode.bit(false,150);
            mode.bit(false,208);mode.bit(false,208);
            split[y+1][x+1]=true;
        }
        for(int i=0;i<16;++i) {
            const int offset=start+4*((i/4)*stride+i%4);
            const auto* tile=image.data()+offset;
            if(!key && sameBlock(tile,last.data()+offset,4)) {
                residual.bit(false,y1Prob[0][0]);
                continue;
            }
            if(!moduleGrid(tile)) {
                coefficients<true>(residual,clockPattern(tile).data());
                continue;
            }
            const int mask=(tile[0]!=0)+2*(tile[2]!=0)+4*(tile[2*stride]!=0)+8*(tile[2*stride+2]!=0);
            if(key && (mask==15 || mask==0) && offset>=stride && offset%stride && predictedSolid(tile)) {
                residual.bit(false,y1Prob[0][0]);
                continue;
            }
            coefficients<true>(residual,qrPatterns[mask].data());
        }
        for(int i=0;i<8;++i) residual.bit(false,255); // UV EOB
    }
}

// WebM: one independently seekable cluster per GOP. Fixed-width offsets
// keep the front-loaded cue table the same size when positions are filled.
void append(Bytes& dst,const Bytes& src) {dst.insert(dst.end(),src.begin(),src.end());}
void number(Bytes& dst,uint64_t value,int bytes) {
    while(bytes) dst.push_back(uint8_t(value>>(8*--bytes)));
}
void elementHeader(Bytes& dst,unsigned id,size_t length) {
    number(dst,id,(std::bit_width(id)+7)/8);
    int n=1;
    while(length>=(uint64_t(1)<<(7*n))-1) ++n;
    number(dst,(uint64_t(1)<<(7*n))|length,n);
}
void element(Bytes& dst,unsigned id,const Bytes& payload) {
    elementHeader(dst,id,payload.size());
    append(dst,payload);
}
void field(Bytes& dst,unsigned id,uint64_t value,int width=1) {
    Bytes b;
    number(b,value,width);
    element(dst,id,b);
}
void text(Bytes& dst,unsigned id,const std::string& value) {
    element(dst,id,Bytes(value.begin(),value.end()));
}

// Retain both entropy headers and reuse the partition buffers across frames.
struct Encoder {
    bool small;
    int width=small?frameW/4:frameW,height=small?frameH/4:frameH;
    const Partition keyHeader=header(true,small),interHeader=header(false,small);
    Partition mode,residual;

    explicit Encoder(bool twoPixel):small(twoPixel) {}

    void addFrame(Bytes& cluster,const Bytes& image,const Bytes& last,int index) {
        const bool key=index==0;
        mode=key?keyHeader:interHeader;
        residual.data.clear();
        residual.low=residual.shift=0;
        residual.range=255;
        if(small) smallBlocks(mode,residual,image,last,key);
        else fullBlocks(mode,residual,image,last,key);
        mode.finish();
        residual.finish();
        // SimpleBlock followed by the little-endian VP8 frame tag and partitions.
        elementHeader(cluster,0xa3,4+(key?10:3)+mode.data.size()+residual.data.size());
        cluster.push_back(0x81);
        number(cluster,index*1000,2);
        cluster.push_back(key?0x80:0);
        const unsigned tag=(unsigned(mode.data.size())<<5)|16|unsigned(!key);
        cluster.push_back(uint8_t(tag));
        cluster.push_back(uint8_t(tag>>8));
        cluster.push_back(uint8_t(tag>>16));
        if(key) {
            cluster.insert(cluster.end(),{0x9d,1,0x2a,uint8_t(width),uint8_t(width>>8),
                                          uint8_t(height),uint8_t(height>>8)});
        }
        append(cluster,mode.data);
        append(cluster,residual.data);
    }
};

constexpr int gop=30;
Bytes cues(const std::vector<size_t>& offsets,size_t base) {
    Bytes list,out;
    for(size_t i=0;i<offsets.size();++i) {
        Bytes pos,point;
        field(pos,0xf7,1);
        field(pos,0xf1,base+offsets[i],4);
        field(point,0xb3,i*gop*1000,4);
        element(point,0xb7,pos);
        element(list,0xbb,point);
    }
    element(out,0x1c53bb6b,list);
    return out;
}
} // namespace

void writeWebM(const std::string& url,int seconds,MovieLayout layout,WebMSize resolution) {
    Encoder encoder(resolution==WebMSize::twoPixel);
    const DirectMovie movie(url,true,layout);
    Bytes ebml,info,video,track,tracks,segment,header;
    field(ebml,0x4286,1);field(ebml,0x42f7,1);
    field(ebml,0x42f2,4);field(ebml,0x42f3,8);
    text(ebml,0x4282,"webm");field(ebml,0x4287,2);field(ebml,0x4285,2);
    element(header,0x1a45dfa3,ebml);
    field(info,0x2ad7b1,1000000,3); // one millisecond time base
    field(info,0x4489,std::bit_cast<uint64_t>(seconds*1000.0),8);
    text(info,0x4d80,"VRCOverlay");text(info,0x5741,"VRCOverlay");
    element(segment,0x1549a966,info);
    field(track,0xd7,1);field(track,0x73c5,1);field(track,0x83,1);
    field(track,0x9c,0);text(track,0x86,"V_VP8");
    field(track,0x23e383,1000000000,4); // 1 fps
    field(video,0xb0,encoder.width,2);field(video,0xba,encoder.height,2);
    element(track,0xe0,video);element(tracks,0xae,track);
    element(segment,0x1654ae6b,tracks);

    Bytes image,last;
    std::vector<size_t> offsets;
    std::vector<Bytes> clusters;
    size_t size=0;
    for(int start=0;start<seconds;start+=gop) {
        offsets.push_back(size);
        Bytes cluster;
        field(cluster,0xe7,start*1000,4);
        for(int i=0;i<gop && start+i<seconds;++i) {
            movie.render(image,start+i);
            encoder.addFrame(cluster,image,last,i);
            image.swap(last);
        }
        element(clusters.emplace_back(),0x1f43b675,cluster);
        size+=clusters.back().size();
        if(size>128*1024*1024) throw std::runtime_error("WebM exceeds size limit");
        if((start+gop)%300==0 && start+gop<seconds)
            std::fprintf(stderr,"frame=%d\n",start+gop);
    }
    auto base=segment.size()+cues(offsets,0).size();
    append(segment,cues(offsets,base));
    number(header,0x18538067,4);
    number(header,(uint64_t(1)<<56)|(segment.size()+size),8);
    auto write=[](const Bytes& bytes) {
        if(fwrite(bytes.data(),1,bytes.size(),stdout)!=bytes.size())
            throw std::runtime_error("WebM output failed");
    };
    write(header);
    write(segment);
    for(auto& cluster:clusters) write(cluster);
}
} // namespace anchor
