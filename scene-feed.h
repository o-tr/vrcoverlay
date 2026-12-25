#pragma once

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <objbase.h>
#include <string>

// One reader in the current Windows session. The viewer owns the control
// block, requests individual pairs and gives each run a new texture name.
// No frame is copied to the control block or saved to disk.
namespace scene_feed {
using Microsoft::WRL::ComPtr;
constexpr ULONGLONG maxAge=120;
constexpr ULONGLONG timeout=1500;

inline bool recent(ULONGLONG now,ULONGLONG stamp,ULONGLONG age) {
    return stamp && now>=stamp && now-stamp<=age;
}
inline DXGI_FORMAT colorFormat(DXGI_FORMAT format) {
    switch(format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return format;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
inline bool validEye(UINT w,UINT h,DXGI_FORMAT format) {
    const UINT bpp=format==DXGI_FORMAT_R16G16B16A16_FLOAT?8:4;
    constexpr UINT maxSide=D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    return w && h && w<=maxSide/2 && h<=maxSide && colorFormat(format)!=DXGI_FORMAT_UNKNOWN &&
           w*h<=256u*1024*1024/(bpp*2); // limit additional GPU memory for the pair
}

struct alignas(8) Signal {
    GUID id;
    LONG64 request; // GetTickCount64, zero when no transfer is requested
    LONG64 attached;
    LONG64 captured;
    LONG revision;
    LONG active;
};

struct Channel {
    HANDLE mapping{};
    Signal* signal{};
    Channel()=default;
    Channel(const Channel&)=delete;
    Channel& operator=(const Channel&)=delete;
    ~Channel(){close();}
    void close() {
        if(signal) UnmapViewOfFile(signal);
        if(mapping) CloseHandle(mapping);
        signal=nullptr;
        mapping=nullptr;
    }
    bool connect(DWORD viewer,bool create) {
        const auto name=std::wstring(L"Local\\VRCOverlay.Scene.2.")+std::to_wstring(viewer);
        if(create) {
            mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Signal),name.c_str());
            if(mapping && GetLastError()==ERROR_ALREADY_EXISTS) {
                close();
                return false;
            }
        } else mapping=OpenFileMappingW(FILE_MAP_READ|FILE_MAP_WRITE,FALSE,name.c_str());
        if(!mapping) return false;
        signal=static_cast<Signal*>(MapViewOfFile(mapping,FILE_MAP_READ|FILE_MAP_WRITE,0,0,sizeof(Signal)));
        if(!signal || (create && FAILED(CoCreateGuid(&signal->id)))) {
            close();
            return false;
        }
        if(create) InterlockedExchange(&signal->active,1);
        return true;
    }
    std::wstring textureName(LONG version) const {
        wchar_t id[40]{};
        StringFromGUID2(signal->id,id,40);
        return std::wstring(L"Local\\VRCOverlay.")+id+L"."+std::to_wstring(version);
    }
};

struct Reader {
    Channel channel;
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<IDXGIKeyedMutex> mutex;
    UINT width{},height{};
    LONG version{};
    LONG attempted{};
    ULONGLONG retryAt{};
    bool failed{};
    ~Reader() {
        if(channel.signal) InterlockedExchange(&channel.signal->active,0);
    }
    bool init(ID3D11Device* dev) {
        return SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&device))) &&
               channel.connect(GetCurrentProcessId(),true);
    }
    bool attached(ULONGLONG now) const {
        return channel.signal && recent(now,InterlockedCompareExchange64(&channel.signal->attached,0,0),timeout);
    }
    void cancel() {
        if(channel.signal) InterlockedExchange64(&channel.signal->request,0);
        view.Reset();
        mutex.Reset();
        version=attempted=0;
        retryAt=0;
        failed=false;
    }
    bool open(LONG current) {
        ComPtr<ID3D11Texture2D> texture;
        const auto key=channel.textureName(current);
        if(FAILED(device->OpenSharedResourceByName(key.c_str(),DXGI_SHARED_RESOURCE_READ,IID_PPV_ARGS(&texture))))
            return false;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if(desc.Width%2 || !validEye(desc.Width/2,desc.Height,desc.Format) ||
           colorFormat(desc.Format)!=desc.Format || desc.ArraySize!=1 ||
           desc.SampleDesc.Count!=1 || desc.MipLevels!=1) return false;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<IDXGIKeyedMutex> sync;
        if(FAILED(device->CreateShaderResourceView(texture.Get(),nullptr,&srv)) ||
           FAILED(texture.As(&sync))) return false;
        width=desc.Width/2;
        height=desc.Height;
        view=std::move(srv);
        mutex=std::move(sync);
        version=current;
        return true;
    }
    // Return immediately on contention. The compositor never waits for us.
    template<typename F> bool read(ULONGLONG now,ULONGLONG since,F draw) {
        auto* s=channel.signal;
        if(!s) return false;
        const auto rev=InterlockedCompareExchange(&s->revision,0,0);
        if(rev>0 && rev!=version && (rev!=attempted || now>=retryAt)) {
            // Drop the old allocation before opening a new size. If it
            // was retired during the handoff, wait for the next revision.
            mutex.Reset();
            view.Reset();
            version=0;
            attempted=rev;
            retryAt=now+250;
            failed=!open(rev);
        }
        if(rev>0 && rev==version && mutex && mutex->AcquireSync(1,0)==S_OK) {
            const auto stamp=ULONGLONG(InterlockedCompareExchange64(&s->captured,0,0));
            const bool fresh=stamp>=since && recent(now,stamp,maxAge) &&
                InterlockedCompareExchange(&s->revision,0,0)==rev;
            if(fresh) {
                try { draw(view.Get(),stamp); }
                catch(...) {mutex->ReleaseSync(0);throw;}
            }
            if(FAILED(mutex->ReleaseSync(0))) return false;
            if(fresh) return true;
        }
        InterlockedExchange64(&s->request,now);
        return false;
    }
};
}
