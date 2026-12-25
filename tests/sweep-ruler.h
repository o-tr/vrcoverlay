#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ostream>
#include <vector>

namespace test {
// Fit the zero of the synthetic scene's color scale and locate the adjacent
// edge of the RGB movie in the same final HMD image. Independent of poses,
// timestamps, QR decoding and the input used by the viewer.
struct Ruler {
    static constexpr int side=1536,lines=16;
    // Readback completes a frame or two later. A ring keeps the HMD
    // callback independent of the GPU and of the previous measurement.
    struct Batch {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> rows,columns;
        int time{};
    };
    static constexpr int capacity=3;
    Batch queue[capacity];
    int front{},queued{};
    std::vector<double> errors[2];
    // Optional signed offsets for a moving synthetic scene.
    struct Edge {int time,eye; bool vertical,reverse; double delta;};
    bool recordEdges=false;
    std::vector<Edge> edges;
    int frames{},incomplete[2]{},seen[2]{},outliers[2]{};
    double worst[2]{};
    int time{},peakTime[2]{};

    bool init(ID3D11Device* device) {
        D3D11_TEXTURE2D_DESC d{};
        d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Usage=D3D11_USAGE_STAGING;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        for(auto& b:queue) {
            d.Width=2*side;d.Height=lines;
            if(FAILED(device->CreateTexture2D(&d,nullptr,&b.rows))) return false;
            d.Width=2*lines;d.Height=side;
            if(FAILED(device->CreateTexture2D(&d,nullptr,&b.columns))) return false;
        }
        return true;
    }

    void measure(int eye,const uint8_t* row,int stride,bool vertical,bool reverse) {
        double sx=0,sy=0,sxy=0,syy=0;
        int n=0,first=0,last=0;
        for(int i=0;i<side;++i) {
            const auto c=row+stride*(reverse?side-i-1:i);
            if(c[2]>235 && c[!vertical]>235 && c[vertical]<195) {
                const int y=c[vertical];
                // Use the inner half to limit perspective curvature.
                if(y>104) continue;
                if(!n) first=y;
                last=y;
                sx+=i+.5;sy+=y;sxy+=(i+.5)*y;syy+=y*y;
                ++n;
            } else if((c[0]>160)+(c[1]>160)+(c[2]>160)==1 &&
                      (c[0]<64)+(c[1]<64)+(c[2]<64)==2) {
                if(n>=6 && first-last>=48) {
                    const double zero=(sx*syy-sxy*sy)/(n*syy-sy*sy);
                    const auto offset=std::abs(i-zero);
                    errors[eye].push_back(offset);
                    if(recordEdges) edges.push_back({time,eye,vertical,reverse,reverse?zero-i:i-zero});
                    if(offset>worst[eye]) {worst[eye]=offset;peakTime[eye]=time;}
                } else if(n>=6 && first>last) ++incomplete[eye];
                break;
            }
        }
    }
    // Read just 16 horizontal and vertical lines per eye. Never wait on
    // the GPU in a display callback and never save or export any image.
    void submit(ID3D11DeviceContext* ctx,ID3D11Texture2D* image,int elapsed) {
        if(queued==capacity) return;
        auto& batch=queue[(front+queued)%capacity];
        batch.time=elapsed;
        for(UINT i=0;i<lines;++i) {
            UINT pos=(2*i+1)*side/(2*lines);
            D3D11_BOX h{0,pos,0,2*side,pos+1,1};
            ctx->CopySubresourceRegion(batch.rows.Get(),0,0,i,0,image,0,&h);
            for(UINT e=0;e<2;++e) {
                UINT x=pos+e*side;
                D3D11_BOX v{x,0,0,x+1,side,1};
                ctx->CopySubresourceRegion(batch.columns.Get(),0,i+e*lines,0,0,image,0,&v);
            }
        }
        ++queued;
    }
    void poll(ID3D11DeviceContext* ctx) {
        if(!queued) return;
        const auto& batch=queue[front];
        time=batch.time;
        D3D11_MAPPED_SUBRESOURCE h{},v{};
        if(FAILED(ctx->Map(batch.columns.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&v))) return;
        if(SUCCEEDED(ctx->Map(batch.rows.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&h))) {
            for(int e=0;e<2;++e) {
                const auto begin=errors[e].size();
                for(int i=0;i<lines;++i) for(bool reverse:{false,true}) {
                    measure(e,static_cast<uint8_t*>(h.pData)+i*h.RowPitch+4*side*e,4,false,reverse);
                    measure(e,static_cast<uint8_t*>(v.pData)+4*(i+lines*e),v.RowPitch,true,reverse);
                }
                if(begin<errors[e].size()) ++seen[e];
                if(std::any_of(errors[e].begin()+begin,errors[e].end(),[](double v){return v>3;}))
                    ++outliers[e];
            }
            ctx->Unmap(batch.rows.Get(),0);
            front=(front+1)%capacity;
            --queued;
            ++frames;
        }
        ctx->Unmap(batch.columns.Get(),0);
    }
    bool verify(std::ostream& out) {
        bool ok=true;
        for(int e=0;e<2;++e) {
            auto& values=errors[e];
            if(values.empty()) return false;
            std::sort(values.begin(),values.end());
            const auto p95=values[values.size()*95/100];
            out<<"Display "<<(e?"R":"L")<<" frames="<<frames<<" edges="<<values.size()
               <<" median="<<values[values.size()/2]<<"px p95="<<p95<<"px p99="<<values[values.size()*99/100]<<"px max="<<values.back()
               <<"px peak_ms="<<peakTime[e]<<" visible="<<seen[e]<<" above3="<<outliers[e]
               <<" incomplete="<<incomplete[e]<<'\n';
            ok &= frames>=800 && seen[e]>=600 && values.size()>=5000 && p95<3 && values.back()<10;
        }
        return ok;
    }
};
} // namespace test
