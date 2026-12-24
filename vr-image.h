#pragma once
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <stdexcept>
#include <string>
#include "anchor.h"

namespace anchor {
using Microsoft::WRL::ComPtr;

inline void checked(HRESULT hr) {
    if(FAILED(hr)) throw std::runtime_error("D3D error "+std::to_string(hr));
}
inline void checked(vr::EVROverlayError e) {
    if(e) throw std::runtime_error(vr::VROverlay()->GetOverlayErrorNameFromEnum(e));
}

struct Mirrors {
    struct Eye {
        ID3D11ShaderResourceView* srv{};
        D3D11_TEXTURE2D_DESC desc{};
        void acquire(vr::EVREye id,ID3D11Device* device) {
            void* p=nullptr;
            auto e=vr::VRCompositor()->GetMirrorTextureD3D11(id,device,&p);
            if(e || !p) throw std::runtime_error("GetMirrorTextureD3D11 error "+std::to_string(e));
            srv=static_cast<ID3D11ShaderResourceView*>(p);
            ComPtr<ID3D11Resource> resource;
            srv->GetResource(&resource);
            ComPtr<ID3D11Texture2D> tex;
            checked(resource.As(&tex));
            tex->GetDesc(&desc);
        }
        ~Eye(){if(srv) vr::VRCompositor()->ReleaseMirrorTextureD3D11(srv);}
        Eye()=default;
        Eye(const Eye&)=delete;
        Eye& operator=(const Eye&)=delete;
    };
    Eye eyes[2];
    void acquire(ID3D11Device* device) {
        for(int i=0;i<2;++i) eyes[i].acquire(vr::EVREye(i),device);
    }
};

inline Camera camera(int index,int width,int height) {
    auto sys=vr::VRSystem();
    auto eye=vr::EVREye(index);
    float left,right,lower,upper;
    sys->GetProjectionRaw(eye,&left,&right,&lower,&upper);
    return Camera::fromOpenVR(Transform::from(sys->GetEyeToHeadTransform(eye)),
                              left,right,lower,upper,width,height);
}

inline ComPtr<ID3DBlob> shader(const char* src,const char* entry,const char* kind) {
    ComPtr<ID3DBlob> code,errors;
    auto hr=D3DCompile(src,strlen(src),nullptr,nullptr,nullptr,entry,kind,0,0,&code,&errors);
    if(FAILED(hr) && errors) throw std::runtime_error(static_cast<char*>(errors->GetBufferPointer()));
    checked(hr);
    return code;
}

struct Quad {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> sampler;
    void init(ID3D11Device* dev,const char* code) {
        const auto vertex=shader(R"(
        struct V {float4 position:SV_POSITION;float2 uv:TEXCOORD;};
        V vs(uint id:SV_VertexID) {
            V v; v.uv=float2((id<<1)&2,id&2);
            v.position=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v;
        })","vs","vs_5_0");
        auto pixel=shader(code,"ps","ps_5_0");
        checked(dev->CreateVertexShader(vertex->GetBufferPointer(),vertex->GetBufferSize(),nullptr,&vs));
        checked(dev->CreatePixelShader(pixel->GetBufferPointer(),pixel->GetBufferSize(),nullptr,&ps));
        D3D11_SAMPLER_DESC s{};
        s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;
        s.MaxLOD=D3D11_FLOAT32_MAX;
        checked(dev->CreateSamplerState(&s,&sampler));
    }
    void draw(ID3D11DeviceContext* ctx,ID3D11RenderTargetView* out,ID3D11ShaderResourceView* in,
              int w,int h,int x=0,int y=0) const {
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->PSSetSamplers(0,1,sampler.GetAddressOf());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D11_VIEWPORT vp{float(x),float(y),float(w),float(h),0,1};
        ctx->RSSetViewports(1,&vp);
        ctx->OMSetRenderTargets(1,&out,nullptr);
        ctx->PSSetShaderResources(0,1,&in);
        ctx->Draw(3,0);
        ID3D11ShaderResourceView* empty=nullptr;
        ctx->PSSetShaderResources(0,1,&empty);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
};

inline D3D11_TEXTURE2D_DESC textureDesc(UINT width,UINT height,DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width=width; d.Height=height;
    d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
    d.Format=format;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    return d;
}

struct Surface {
    ComPtr<ID3D11Texture2D> tex,stage;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    void init(ID3D11Device* dev,int w,int h,DXGI_FORMAT format,bool readable=false) {
        auto d=textureDesc(w,h,format);
        checked(dev->CreateTexture2D(&d,nullptr,&tex));
        checked(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv));
        checked(dev->CreateRenderTargetView(tex.Get(),nullptr,&rtv));
        if(readable) {
            d.BindFlags=0;
            d.Usage=D3D11_USAGE_STAGING;
            d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            checked(dev->CreateTexture2D(&d,nullptr,&stage));
        }
    }
};

} // namespace anchor
