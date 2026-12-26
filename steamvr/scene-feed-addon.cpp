// ReShade SDK add-on for SteamVR's 64-bit D3D11 compositor.
#include "scene-feed.h"
#include <reshade.hpp>
#include <filesystem>

namespace {
using namespace scene_feed;
namespace api=reshade::api;
using reshade::addon_event;

// ReShade may load for multiple executables in a SteamVR installation.
// Never register any callbacks outside the compositor itself.
bool compositor(HMODULE module) noexcept {
    try {
        wchar_t host[1024]{},addon[1024]{};
        const auto h=GetModuleFileNameW(nullptr,host,1024);
        const auto m=GetModuleFileNameW(module,addon,1024);
        if(!h || h>=1024 || !m || m>=1024) return false;
        namespace fs=std::filesystem;
        auto folder=fs::path(host).parent_path();
        return fs::path(host).filename()==L"vrcompositor.exe" && folder.filename()==L"win64" &&
            folder.parent_path().filename()==L"bin" && fs::path(addon).parent_path()==folder &&
            fs::is_regular_file(folder/L"vrserver.exe") && fs::is_regular_file(folder/L"vrpathreg.exe");
    } catch(...) {return false;}
}

DWORD viewerPid() {
    auto window=FindWindowW(L"OverlaySyncPreview",nullptr);
    DWORD pid{};
    if(!window || !GetWindowThreadProcessId(window,&pid) || !pid) return 0;
    auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process) return 0;
    wchar_t path[1024]{};
    DWORD size=1024;
    const auto ok=QueryFullProcessImageNameW(process,0,path,&size);
    CloseHandle(process);
    if(!ok || !size || size>=std::size(path)) return 0;
    auto file=wcsrchr(path,L'\\');
    return file && _wcsicmp(file+1,L"overlaysync.exe")==0?pid:0;
}

struct Output {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle{};
    ULONGLONG nextAllocation{};
    ~Output(){ if(handle) CloseHandle(handle); }
    void clear() {
        mutex.Reset();
        texture.Reset();
        if(handle) CloseHandle(handle);
        handle=nullptr;
    }
    bool prepare(ID3D11Device* device,const D3D11_TEXTURE2D_DESC& src,Channel& channel,ULONGLONG now) {
        if(texture && mutex && handle) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            ComPtr<ID3D11Device> owner;
            texture->GetDevice(&owner);
            if(desc.Width==src.Width*2 && desc.Height==src.Height &&
               desc.Format==colorFormat(src.Format) && device==owner.Get()) return true;
        }
        // During a mode switch old and new resources can alternate. Never
        // reallocate every frame or spin on an exhausted GPU.
        if(now<nextAllocation) return false;
        nextAllocation=now+1000;
        clear();
        D3D11_TEXTURE2D_DESC d{};
        d.Width=src.Width*2;
        d.Height=src.Height;
        d.Format=colorFormat(src.Format);
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ComPtr<IDXGIResource1> resource;
        const auto previous=InterlockedCompareExchange(&channel.signal->revision,0,0);
        if(previous<0 || previous==LONG_MAX) return false;
        const auto version=previous+1;
        const auto name=channel.textureName(version);
        if(FAILED(device->CreateTexture2D(&d,nullptr,&texture)) ||
           FAILED(texture.As(&resource)) || FAILED(texture.As(&mutex)) ||
           FAILED(resource->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ,name.c_str(),&handle))) {
            clear();
            return false;
        }
        nextAllocation=now+200;
        InterlockedExchange(&channel.signal->revision,version);
        return true;
    }
};

struct Eye {
    ComPtr<ID3D11Texture2D> texture;
    D3D11_TEXTURE2D_DESC desc{};
    UINT slice{};
    bool read(ID3D11ShaderResourceView* view) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        view->GetDesc(&srv);
        if(srv.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
            if(srv.Texture2DArray.ArraySize!=1 || srv.Texture2DArray.MostDetailedMip!=0) return false;
            slice=srv.Texture2DArray.FirstArraySlice;
        } else if(srv.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D || srv.Texture2D.MostDetailedMip) return false;
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        if(!resource || FAILED(resource.As(&texture))) return false;
        texture->GetDesc(&desc);
        constexpr UINT shared=D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE|
                              D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        return desc.ArraySize<=2 && slice<desc.ArraySize && desc.MipLevels && desc.SampleDesc.Count==1 &&
            (desc.MiscFlags&shared) && validEye(desc.Width,desc.Height,desc.Format) &&
            colorFormat(srv.Format)==colorFormat(desc.Format);
    }
    bool sameImage(const Eye& other) const {
        return texture.Get()==other.texture.Get() && slice==other.slice;
    }
    bool pair(const Eye& other) const {
        return desc.Width==other.desc.Width && desc.Height==other.desc.Height &&
            colorFormat(desc.Format)==colorFormat(other.desc.Format) &&
            !sameImage(other);
    }
};

struct Writer {
    static constexpr ULONGLONG pairAge=45;
    Channel channel;
    Output output;
    ULONGLONG nextConnect{},lastRequest{};
    Eye eyes[2];
    api::command_list* source{};
    api::device* sourceDevice{};
    int count{};
    ULONGLONG time{};

    void nextFrame() {
        eyes[0]={};
        eyes[1]={};
        source=nullptr;
        sourceDevice=nullptr;
        count=0;
    }
    void disconnect() {
        nextFrame();
        output.clear();
        channel.close();
        lastRequest=0;
    }
    void poll(ULONGLONG now) {
        if(now<nextConnect) return;
        nextConnect=now+300;
        if(!channel.signal) {
            const auto pid=viewerPid();
            if(!pid || !channel.connect(pid,false)) return;
            lastRequest=now;
        }
        auto s=channel.signal;
        // A viewer can keep requesting frames while a render path is
        // temporarily missing the expected descriptor bindings.
        if(recent(now,InterlockedCompareExchange64(&s->request,0,0),maxAge)) lastRequest=now;
        if(!InterlockedCompareExchange(&s->active,0,0) || !recent(now,lastRequest,timeout*2)) {
            disconnect();
            return;
        }
        InterlockedExchange64(&s->attached,now);
    }
    void submit(api::command_list* list,const api::descriptor_table_update& descriptors) {
        if(!channel.signal) return;
        const auto now=GetTickCount64();
        if(count && !recent(now,time,pairAge)) nextFrame();
        if(count>=2) return;
        const auto request=InterlockedCompareExchange64(&channel.signal->request,0,0);
        if(!recent(now,request,maxAge)) return;
        lastRequest=now;
        channel.count(&Transfers::bindings);
        // A direct-mode driver may only draw overlays here. Even after
        // a successful scene capture, a single slot can be an overlay.
        // Require the scene history and only copy its current image.
        const auto* handles=static_cast<const api::resource_view*>(descriptors.descriptors);
        if(!handles || !handles[0].handle) return;
        channel.count(&Transfers::primary);
        if(!handles[1].handle || !handles[2].handle) {
            channel.count(&Transfers::reduced);
            channel.count(&Transfers::rejected);
            return;
        }
        Eye eye;
        if(!eye.read(reinterpret_cast<ID3D11ShaderResourceView*>(handles[0].handle))) {
            channel.count(&Transfers::rejected);
            return;
        }
        // Rebinding an eye must not poison the rest of this submission.
        // Never pair across contexts, layouts, sizes or formats.
        if(count && (source!=list || !eye.pair(eyes[0]))) {
            channel.count(eye.sameImage(eyes[0]) ? &Transfers::duplicates : &Transfers::conflicts);
            nextFrame();
        }
        if(!count) {
            time=now;
            source=list;
            sourceDevice=list->get_device();
        }
        eyes[count++]=std::move(eye);
        if(count==2) channel.count(&Transfers::pairs);
    }

    // Descriptors may be recorded on a deferred context. Publish only at
    // submission to the immediate context. No CPU readback
    // and no waiting on the viewer in the compositor's rendering thread.
    void publish(api::device* submitted) {
        const auto now=GetTickCount64();
        poll(now);
        if(!channel.signal || !recent(now,InterlockedCompareExchange64(&channel.signal->request,0,0),maxAge))
            return;
        channel.count(&Transfers::batches);
        if(count!=2 || sourceDevice!=submitted || !recent(now,time,pairAge) ||
           !InterlockedCompareExchange(&channel.signal->active,0,0)) return;
        ComPtr<ID3D11Device> device,other;
        eyes[0].texture->GetDevice(&device);
        eyes[1].texture->GetDevice(&other);
        if(!device || device.Get()!=other.Get() || FAILED(device->GetDeviceRemovedReason())) return;
        const auto& desc=eyes[0].desc;
        if(!output.prepare(device.Get(),desc,channel,now)) return;
        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        if(!ctx) return;
        const auto acquired=output.mutex->AcquireSync(0,0);
        if(acquired==WAIT_TIMEOUT) {
            channel.count(&Transfers::busy);
            return; // the viewer still owns the pair
        }
        if(acquired!=S_OK) {
            output.clear();
            return;
        }
        for(int i=0;i<2;++i)
            ctx->CopySubresourceRegion(output.texture.Get(),0,i*desc.Width,0,0,eyes[i].texture.Get(),
                                       D3D11CalcSubresource(0,eyes[i].slice,eyes[i].desc.MipLevels),nullptr);
        InterlockedExchange64(&channel.signal->captured,time);
        InterlockedExchange64(&channel.signal->request,0);
        if(output.mutex->ReleaseSync(1)!=S_OK) output.clear();
        else channel.count(&Transfers::sent);
    }
};
Writer writer;
SRWLOCK guard=SRWLOCK_INIT;

// D3D calls can re-enter the dispatcher. A busy or nested callback must
// never block the compositor, nor may a C++ exception escape into it.
template<class F> void tryFrame(F action) noexcept {
    if(!TryAcquireSRWLockExclusive(&guard)) return;
    try { action(); }
    catch(...) { writer.disconnect(); }
    ReleaseSRWLockExclusive(&guard);
}

void descriptors(api::command_list* list,api::shader_stage stage,api::pipeline_layout,uint32_t,
                 const api::descriptor_table_update& update) noexcept {
    if(stage!=api::shader_stage::pixel || update.type!=api::descriptor_type::shader_resource_view ||
       update.binding!=0 || update.array_offset || update.count!=16 || !list) return;
    tryFrame([&] {
        auto* device=list->get_device();
        if(device && device->get_api()==api::device_api::d3d11) writer.submit(list,update);
    });
}
void publishFrame(api::command_queue* queue,api::command_list* immediate=nullptr) noexcept {
    if(!queue) return;
    tryFrame([&] {
        if(immediate && queue->get_immediate_command_list()!=immediate) return;
        auto* device=queue->get_device();
        if(!device || device->get_api()!=api::device_api::d3d11) return;
        writer.publish(device);
        // A flush from a separate D3D11 device cannot submit these eyes.
        if(writer.sourceDevice==device || !recent(GetTickCount64(),writer.time,Writer::pairAge))
            writer.nextFrame();
    });
}

// A virtual HMD has no desktop swap chain. Flush of the immediate
// context or completion of its submitted command list closes a frame.
void execute(api::command_queue* queue,api::command_list* list) {
    if(list) publishFrame(queue,list);
}
void executed(api::command_queue* queue,api::command_list*) { publishFrame(queue); }
void present(api::command_queue* queue,api::swapchain*,const api::rect*,const api::rect*,uint32_t,const api::rect*) {
    publishFrame(queue);
}

}

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module,HMODULE runtime) {
    if(!compositor(module) || !reshade::register_addon(module,runtime)) return false;
    reshade::register_event<addon_event::push_descriptors>(descriptors);
    reshade::register_event<addon_event::execute_command_list>(execute);
    reshade::register_event<addon_event::finish_execute_command_list>(executed);
    reshade::register_event<addon_event::present>(present);
    return true;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module,HMODULE runtime) {
    reshade::unregister_addon(module,runtime);
    AcquireSRWLockExclusive(&guard);
    writer.disconnect();
    ReleaseSRWLockExclusive(&guard);
}
