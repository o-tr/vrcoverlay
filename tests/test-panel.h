#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <string>

namespace test {
using Microsoft::WRL::ComPtr;
// Private measurement port of the dummy display. Only the synthetic scene
// and the test driver use it. Neither the viewer nor the add-on has access.
struct Panel {
    static constexpr UINT side=1536;
    ComPtr<ID3D11Texture2D> frame;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle{};
    Panel()=default;
    Panel(const Panel&)=delete;
    ~Panel(){close();}
    void close() {
        if(handle) CloseHandle(handle);
        handle=nullptr;
        frame.Reset();
        mutex.Reset();
    }
    bool init(ID3D11Device* device,bool producer) {
        wchar_t id[33]{};
        if(GetEnvironmentVariableW(L"OVERLAYSYNC_TEST_SESSION",id,33)!=32 ||
           wcsspn(id,L"0123456789abcdef")!=32) return false;
        const auto name=std::wstring(L"Local\\OverlaySync-TestPanel-")+id;
        if(producer) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width=side*2;
            d.Height=side;
            d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            d.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
            ComPtr<IDXGIResource1> dxgi;
            if(FAILED(device->CreateTexture2D(&d,nullptr,&frame)) || FAILED(frame.As(&dxgi)) ||
               FAILED(dxgi->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ,name.c_str(),&handle))) return false;
        } else {
            ComPtr<ID3D11Device1> dev;
            if(FAILED(device->QueryInterface(IID_PPV_ARGS(&dev))) ||
               FAILED(dev->OpenSharedResourceByName(name.c_str(),DXGI_SHARED_RESOURCE_READ,IID_PPV_ARGS(&frame))))
                return false;
        }
        return SUCCEEDED(frame.As(&mutex));
    }
    void present(ID3D11DeviceContext* ctx,ID3D11Texture2D* display) {
        if(mutex->AcquireSync(0,0)!=S_OK) return;
        ctx->CopyResource(frame.Get(),display);
        mutex->ReleaseSync(1);
    }
    bool sample(ID3D11DeviceContext* ctx,ID3D11Texture2D* local) {
        if(mutex->AcquireSync(1,0)!=S_OK) return false;
        ctx->CopyResource(local,frame.Get());
        return mutex->ReleaseSync(0)==S_OK;
    }
};
}
